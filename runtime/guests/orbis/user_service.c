#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"

#include <stdatomic.h>

#define USER_NOT_INITIALIZED UINT32_C(0x80960002)
#define USER_ALREADY_INITIALIZED UINT32_C(0x80960003)
#define USER_INVALID_ARGUMENT UINT32_C(0x80960005)
#define USER_NO_EVENT UINT32_C(0x80960007)

enum { USER_STOPPED, USER_LOGIN_PENDING, USER_ACTIVE, USER_EVENT_LOGIN = 0 };

static atomic_int g_state;

void rl_orbis_user_service_reset(void)
{
    atomic_store(&g_state, USER_STOPPED);
}

bool rl_orbis_user_service_initialized(void)
{
    return atomic_load(&g_state) != USER_STOPPED;
}

uint64_t h_sceUserServiceInitialize(rl_orbis_call *k)
{
    if (k->a[0]) {
        uint32_t priority;
        if (!rl_orbis_guest_accessible(k->a[0], sizeof priority, RL_VM_R) || !rl_orbis_read(k->a[0], &priority, sizeof priority))
            rl_orbis_stop("orbis-user-service", "sceUserServiceInitialize: unreadable priority");
        if (priority < 0x100 || priority > 0x2ff)
            return USER_INVALID_ARGUMENT;
    }
    int stopped = USER_STOPPED;
    return atomic_compare_exchange_strong(&g_state, &stopped, USER_LOGIN_PENDING) ? 0 : USER_ALREADY_INITIALIZED;
}

uint64_t h_sceUserServiceTerminate(rl_orbis_call *k)
{
    (void)k;
    return atomic_exchange(&g_state, USER_STOPPED) == USER_STOPPED ? USER_NOT_INITIALIZED : 0;
}

static uint64_t write_ids(uint64_t addr, const int32_t *ids, size_t bytes, const char *fn)
{
    if (atomic_load(&g_state) == USER_STOPPED)
        return USER_NOT_INITIALIZED;
    if (!addr || !rl_orbis_guest_accessible(addr, bytes, RL_VM_W) || !rl_orbis_write(addr, ids, bytes))
        rl_orbis_stop("orbis-user-service", "%s: unwritable user ID output", fn);
    return 0;
}

uint64_t h_sceUserServiceGetInitialUser(rl_orbis_call *k)
{
    const int32_t id = RL_ORBIS_LOCAL_USER_ID;
    return write_ids(k->a[0], &id, sizeof id, "sceUserServiceGetInitialUser");
}

uint64_t h_sceUserServiceGetLoginUserIdList(rl_orbis_call *k)
{
    const int32_t ids[] = { RL_ORBIS_LOCAL_USER_ID, -1, -1, -1 };
    return write_ids(k->a[0], ids, sizeof ids, "sceUserServiceGetLoginUserIdList");
}

uint64_t h_sceUserServiceGetEvent(rl_orbis_call *k)
{
    const int state = atomic_load(&g_state);
    if (state == USER_STOPPED)
        return USER_NOT_INITIALIZED;
    if (!k->a[0] && state == USER_ACTIVE)
        return USER_INVALID_ARGUMENT;
    if (!k->a[0])
        rl_orbis_stop("orbis-user-service", "sceUserServiceGetEvent: null event output");
    int pending = USER_LOGIN_PENDING;
    if (!atomic_compare_exchange_strong(&g_state, &pending, USER_ACTIVE))
        return pending == USER_STOPPED ? USER_NOT_INITIALIZED : USER_NO_EVENT;
    const int32_t event[] = { USER_EVENT_LOGIN, RL_ORBIS_LOCAL_USER_ID };
    if (!rl_orbis_guest_accessible(k->a[0], sizeof event, RL_VM_W) || !rl_orbis_write(k->a[0], event, sizeof event))
        rl_orbis_stop("orbis-user-service", "sceUserServiceGetEvent: unwritable event output");
    return 0;
}
