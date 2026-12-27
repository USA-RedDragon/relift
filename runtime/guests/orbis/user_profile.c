#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"
#include "console_policy.h"

#define USER_PROFILE_NOT_INITIALIZED UINT32_C(0x80960002)
#define USER_PROFILE_PARAMETER UINT32_C(0x80960005)
#define USER_PROFILE_NOT_LOGGED_IN UINT32_C(0x80960009)

static const struct {
    char name[17];
    uint32_t chat_transcription, hold_delay, trigger_effect, vibration, zoom, zoom_follow_focus;
} local_profile = {
    .name = "User1",
    .chat_transcription = 0,
    .hold_delay = 0,
    .trigger_effect = 1,
    .vibration = 1,
    .zoom = 0,
    .zoom_follow_focus = 1,
};

static void write_profile_value(uint64_t dest, const void *src, size_t size, const char *api)
{
    if (!dest || !rl_orbis_guest_accessible(dest, size, RL_VM_W) || !rl_orbis_write(dest, src, size))
        rl_orbis_stop("orbis-user-profile", "%s: unwritable profile output", api);
}

uint64_t h_sceUserServiceGetUserName(rl_orbis_call *k)
{
    const char *api = "sceUserServiceGetUserName";
    if (!rl_orbis_user_service_initialized())
        rl_orbis_stop("orbis-user-profile", "%s: client not initialized", api);
    if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        return USER_PROFILE_NOT_LOGGED_IN;
    if (k->a[2] != sizeof local_profile.name)
        rl_orbis_stop("orbis-user-profile", "%s: unsupported name buffer length", api);
    write_profile_value(k->a[1], local_profile.name, sizeof local_profile.name, api);
    return 0;
}

static uint64_t read_accessibility(rl_orbis_call *k, uint32_t setting, const char *api)
{
    if (!rl_orbis_user_service_initialized())
        return USER_PROFILE_NOT_INITIALIZED;
    if ((uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        return USER_PROFILE_NOT_LOGGED_IN;
    write_profile_value(k->a[1], &setting, sizeof setting, api);
    return 0;
}

uint64_t h_sceUserServiceGetAccessibilityChatTranscription(rl_orbis_call *k)
{
    return read_accessibility(k, local_profile.chat_transcription, "sceUserServiceGetAccessibilityChatTranscription");
}

uint64_t h_sceUserServiceGetAccessibilityPressAndHoldDelay(rl_orbis_call *k)
{
    return read_accessibility(k, local_profile.hold_delay, "sceUserServiceGetAccessibilityPressAndHoldDelay");
}

uint64_t h_sceUserServiceGetAccessibilityTriggerEffect(rl_orbis_call *k)
{
    return read_accessibility(k, local_profile.trigger_effect, "sceUserServiceGetAccessibilityTriggerEffect");
}

uint64_t h_sceUserServiceGetAccessibilityVibration(rl_orbis_call *k)
{
    return read_accessibility(k, local_profile.vibration, "sceUserServiceGetAccessibilityVibration");
}

uint64_t h_sceUserServiceGetAccessibilityZoomEnabled(rl_orbis_call *k)
{
    return read_accessibility(k, local_profile.zoom, "sceUserServiceGetAccessibilityZoomEnabled");
}

uint64_t h_sceUserServiceGetAccessibilityZoomFollowFocus(rl_orbis_call *k)
{
    if (!k->a[1] && (uint32_t)k->a[0] == RL_ORBIS_LOCAL_USER_ID && rl_orbis_user_service_initialized())
        return USER_PROFILE_PARAMETER;
    return read_accessibility(k, local_profile.zoom_follow_focus, "sceUserServiceGetAccessibilityZoomFollowFocus");
}

uint64_t h_sceUserServiceGetAgeLevel(rl_orbis_call *k)
{
    const char *api = "sceUserServiceGetAgeLevel";
    if (rl_orbis_user_service_initialized() && (uint32_t)k->a[0] == UINT32_C(0xff) && k->a[1] &&
        rl_orbis_guest_accessible(k->a[1], sizeof(uint32_t), RL_VM_W))
        return USER_PROFILE_NOT_LOGGED_IN;
    if (!rl_orbis_user_service_initialized() || (uint32_t)k->a[0] != RL_ORBIS_LOCAL_USER_ID)
        rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "age lookup outside the local-user profile is not modeled");
    write_profile_value(k->a[1], &rl_orbis_console_defaults.local_age_level, sizeof(uint32_t), api);
    return 0;
}

uint64_t h_sceUserServiceGetGamePresets(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-user-profile", "sceUserServiceGetGamePresets", "virtual preset policy is not configured");
}
