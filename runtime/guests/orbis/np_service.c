#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"
#include <stdatomic.h>
#include <stdlib.h>

#define NP_SIGNED_OUT UINT32_C(0x80550006)

static atomic_bool entitlement_count_warned, entitlement_init_warned;

static bool entitlement_zero_record(uint64_t address)
{
    uint8_t record[32];
    if (!address || !rl_orbis_guest_accessible(address, sizeof record, RL_VM_RW) ||
        !rl_orbis_read(address, record, sizeof record))
        return false;
    for (size_t i = 0; i < sizeof record; ++i)
        if (record[i])
            return false;
    return true;
}

uint64_t h_sceNpEntitlementAccessInitialize(rl_orbis_call *k)
{
    const char *api = "sceNpEntitlementAccessInitialize";
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-entitlement", api, "local initialization requires an exact RELIFT_ORBIS_ASSUME entry");
    const uint64_t a = k->a[0], b = k->a[1];
    if ((a > b ? a - b : b - a) < 32 || !entitlement_zero_record(a) || !entitlement_zero_record(b))
        rl_orbis_stop_import_args(k->a, "orbis-entitlement", api, "requires two distinct readable and writable zeroed 32-byte buffers");
    if (!atomic_exchange(&entitlement_init_warned, true))
        rl_log(RL_LOG_WARN, "orbis-entitlement", "%s: assuming offline initialization without entitlement changes", api);
    return 0;
}

uint64_t h_sceNpEntitlementAccessGetAddcontEntitlementInfoList(rl_orbis_call *k)
{
    const char *api = "sceNpEntitlementAccessGetAddcontEntitlementInfoList";
    const uint32_t empty = 0;
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-entitlement", api, "local count query requires an exact RELIFT_ORBIS_ASSUME entry");
    if (k->a[0] || k->a[1] || k->a[2] || !k->a[3] ||
        !rl_orbis_guest_accessible(k->a[3], sizeof empty, RL_VM_W) ||
        !rl_orbis_write(k->a[3], &empty, sizeof empty))
        rl_orbis_stop_import_args(k->a, "orbis-entitlement", api, "only label-zero count queries with writable output are supported");
    if (!atomic_exchange(&entitlement_count_warned, true))
        rl_log(RL_LOG_WARN, "orbis-entitlement", "%s: assuming a local empty entitlement count", api);
    return 0;
}

/** @brief PS5 local user's int32_t state, obSCEne (MIT OR Apache-2.0),
 * de5efc406319ade18df00654025494804405a7fb, wave2_checks.inc:5605,5645-5673;
 * report-20261018-gt14-census.log:2715-2718,2756-2758. The report does not label
 * PSN sign-in state, but separately measures the signed-out account ID refusal.
 * Relift exposes the measured local-user value for its signed-out console.
 */
uint64_t h_sceNpGetState(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        rl_orbis_stop_import_args(k->a, "orbis-np", "sceNpGetState", "unknown local user");
    const int32_t state = 1;
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof state, RL_VM_W) ||
        !rl_orbis_write(k->a[1], &state, sizeof state))
        rl_orbis_stop_import_args(k->a, "orbis-np", "sceNpGetState", "unwritable state output");
    return 0;
}

uint64_t h_sceNpGetAccountCountryA(rl_orbis_call *k)
{
    const char *api = "sceNpGetAccountCountryA";
    size_t i = 0;
    while (i < 6 && !k->a[i])
        ++i;
    if (i == 6)
        return UINT32_C(0x80550003);
    if (!rl_orbis_local_control(api))
        rl_orbis_stop_import_args(k->a, "orbis-np", api, "country lookup ABI is not modeled");
    const uint32_t user = (uint32_t)k->a[0];
    if (!user && !k->a[1])
        return UINT32_C(0x80550003);
    if (user != RL_ORBIS_LOCAL_USER_ID)
        rl_orbis_stop_import_args(k->a, "orbis-np", api, "unknown local user");
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], 1, RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-np", api, "country output is not writable");
    static atomic_bool warned;
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-np", "%s: assuming a signed-out local user without writing a country", api);
    return NP_SIGNED_OUT;
}

enum { NP_STATE_SLOTS = 8, NP_REACH = NP_STATE_SLOTS, NP_PREMIUM, NP_SLOTS };

static pthread_mutex_t callback_lock = PTHREAD_MUTEX_INITIALIZER;
static struct np_slot {
    uint64_t fn, userdata, ticket;
} callbacks[NP_SLOTS];
static uint64_t next_ticket;
static bool dispatching;
static pthread_mutex_t trophy_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t trophy_context, trophy_handle, trophy_next;
static atomic_bool trophy_registration_warned;
static struct rl_orbis_trophy_catalog *trophy_set;

static void trophy_clear(void)
{
    free(trophy_set);
    trophy_set = NULL;
}

static uint64_t trophy_local(rl_orbis_call *k, const char *name, bool context, bool create)
{
    uint32_t *slot = context ? &trophy_context : &trophy_handle;
    if (create && (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], 4, RL_VM_W) ||
                   (context && ((uint32_t)k->a[1] != RL_ORBIS_LOCAL_USER_ID || (uint32_t)k->a[2] || k->a[3] ||
                                !rl_orbis_user_service_initialized()))))
        rl_orbis_stop("orbis-trophy", "%s: unsupported local trophy arguments", name);
    pthread_mutex_lock(&trophy_lock);
    bool ok = false;
    if (create && !*slot && (!context || trophy_next < INT32_MAX)) {
        uint32_t id = context ? trophy_next + 1 : 1;
        uint32_t output = RL_HOST_BE ? __builtin_bswap32(id) : id;
        ok = rl_orbis_write(k->a[0], &output, sizeof output);
        if (ok) {
            *slot = id;
            if (context)
                trophy_next = id;
        }
    } else if (!create && *slot && *slot == (uint32_t)k->a[0]) {
        *slot = 0;
        if (context)
            trophy_clear();
        ok = true;
    }
    pthread_mutex_unlock(&trophy_lock);
    if (!ok)
        rl_orbis_stop("orbis-trophy", "%s: unsupported local trophy state", name);
    return 0;
}

uint64_t h_sceNpTrophy2CreateContext(rl_orbis_call *k)
{
    return trophy_local(k, "sceNpTrophy2CreateContext", true, true);
}

uint64_t h_sceNpTrophy2CreateHandle(rl_orbis_call *k)
{
    return trophy_local(k, "sceNpTrophy2CreateHandle", false, true);
}

uint64_t h_sceNpTrophy2DestroyContext(rl_orbis_call *k)
{
    return trophy_local(k, "sceNpTrophy2DestroyContext", true, false);
}

uint64_t h_sceNpTrophy2DestroyHandle(rl_orbis_call *k)
{
    return trophy_local(k, "sceNpTrophy2DestroyHandle", false, false);
}

uint64_t h_sceNpTrophy2RegisterContext(rl_orbis_call *k)
{
    const char *api = "sceNpTrophy2RegisterContext", *option = "trophy2-offline-registration";
    bool local = rl_orbis_local_control(option);
    if (!local && !rl_orbis_local_control(api))
        rl_orbis_stop("orbis-trophy", "%s: offline registration is unverified; requires an exact RELIFT_ORBIS_ASSUME entry", api);
    pthread_mutex_lock(&trophy_lock);
    if (!trophy_context || !trophy_handle || trophy_context != (uint32_t)k->a[0] ||
        trophy_handle != (uint32_t)k->a[1] || k->a[2]) {
        pthread_mutex_unlock(&trophy_lock);
        rl_orbis_stop("orbis-trophy", "%s: unsupported local trophy registration arguments", api);
    }
    const char *reason = "offline registration is unverified";
    bool load = local && !trophy_set;
    if (load)
        trophy_set = rl_orbis_trophy_load(&reason);
    bool registered = local && trophy_set;
    pthread_mutex_unlock(&trophy_lock);
    if (load)
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: %s: %s", api, option,
               registered ? "assuming local registration, all trophies locked" : reason);
    if (!local && !atomic_exchange(&trophy_registration_warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: %s; assuming local refusal", api, reason);
    return registered ? 0 : UINT32_C(0x8055060a);
}

void rl_orbis_np_callbacks_reset(void)
{
    atomic_store(&entitlement_count_warned, false);
    atomic_store(&trophy_registration_warned, false);
    pthread_mutex_lock(&trophy_lock);
    trophy_clear();
    trophy_context = trophy_handle = trophy_next = 0;
    pthread_mutex_unlock(&trophy_lock);
    pthread_mutex_lock(&callback_lock);
    memset(callbacks, 0, sizeof callbacks);
    next_ticket = 0;
    dispatching = false;
    pthread_mutex_unlock(&callback_lock);
}

static uint64_t register_callback(rl_orbis_call *k, unsigned first, unsigned end, const char *api)
{
    if (!k->a[0])
        return UINT32_C(0x80550003);
    if (!rl_orbis_guest_accessible(k->a[0], 1, RL_VM_X))
        rl_orbis_stop("orbis-np", "%s: callback is not executable", api);
    pthread_mutex_lock(&callback_lock);
    unsigned slot = end;
    for (unsigned i = first; i < end; ++i) {
        if (callbacks[i].fn && (first || callbacks[i].fn == k->a[0])) {
            pthread_mutex_unlock(&callback_lock);
            return UINT32_C(0x80550008);
        }
        if (!callbacks[i].fn && slot == end)
            slot = i;
    }
    if (slot < end)
        callbacks[slot] = (struct np_slot){k->a[0], k->a[1], first == NP_PREMIUM ? 0 : ++next_ticket};
    pthread_mutex_unlock(&callback_lock);
    if (slot == end)
        return UINT32_C(0x8055001d);
    return first ? 0 : slot + 1;
}

static uint64_t unregister_callback(unsigned slot)
{
    pthread_mutex_lock(&callback_lock);
    bool present = callbacks[slot].fn != 0;
    callbacks[slot] = (struct np_slot){0};
    pthread_mutex_unlock(&callback_lock);
    return present ? 0 : UINT32_C(0x80550009);
}

uint64_t h_sceNpRegisterStateCallbackA(rl_orbis_call *k)
{
    return register_callback(k, 0, NP_STATE_SLOTS, "sceNpRegisterStateCallbackA");
}

uint64_t h_sceNpUnregisterStateCallbackA(rl_orbis_call *k)
{
    uint32_t id = (uint32_t)k->a[0];
    if (!id || id > NP_STATE_SLOTS)
        rl_orbis_stop("orbis-np", "sceNpUnregisterStateCallbackA: id outside 1..8");
    return unregister_callback(id - 1);
}

uint64_t h_sceNpRegisterNpReachabilityStateCallback(rl_orbis_call *k)
{
    return register_callback(k, NP_REACH, NP_REACH + 1, "sceNpRegisterNpReachabilityStateCallback");
}

uint64_t h_sceNpUnregisterNpReachabilityStateCallback(rl_orbis_call *k)
{
    (void)k;
    return unregister_callback(NP_REACH);
}

uint64_t h_sceNpRegisterPremiumEventCallback(rl_orbis_call *k)
{
    return register_callback(k, NP_PREMIUM, NP_PREMIUM + 1, "sceNpRegisterPremiumEventCallback");
}

uint64_t h_sceNpUnregisterPremiumEventCallback(rl_orbis_call *k)
{
    (void)k;
    return unregister_callback(NP_PREMIUM);
}

uint64_t h_sceNpCheckCallback(rl_orbis_call *k)
{
    pthread_mutex_lock(&callback_lock);
    if (dispatching) {
        pthread_mutex_unlock(&callback_lock);
        return 0;
    }
    dispatching = true;
    uint64_t through = next_ticket;
    for (unsigned i = 0; i <= NP_REACH; ++i) {
        struct np_slot cb = callbacks[i];
        if (!cb.ticket || cb.ticket > through)
            continue;
        callbacks[i].ticket = 0;
        pthread_mutex_unlock(&callback_lock);
        (void)rl_orbis_call_guest(k->c, cb.fn, RL_ORBIS_LOCAL_USER_ID, i == NP_REACH ? 0 : 1, cb.userdata);
        pthread_mutex_lock(&callback_lock);
        if (rl_common(k->c)->pend.kind != RL_PEND_NONE)
            break;
    }
    dispatching = false;
    pthread_mutex_unlock(&callback_lock);
    return 0;
}

uint64_t h_sceNpGetAccountIdA(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        rl_orbis_stop("orbis-np", "sceNpGetAccountIdA: unknown local user");
    const uint64_t account = 0;
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof account, RL_VM_W) ||
        !rl_orbis_write(k->a[1], &account, sizeof account))
        rl_orbis_stop("orbis-np", "sceNpGetAccountIdA: unwritable account output");
    return NP_SIGNED_OUT;
}
