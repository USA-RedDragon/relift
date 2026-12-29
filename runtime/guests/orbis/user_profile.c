#include "orbis_int.h"
#include "hle_handlers.h"
#include "user_service.h"
#include "console_policy.h"

#include <inttypes.h>

#define USER_PROFILE_NOT_INITIALIZED UINT32_C(0x80960002)
#define USER_PROFILE_PARAMETER UINT32_C(0x80960005)
#define USER_PROFILE_NOT_LOGGED_IN UINT32_C(0x80960009)
#define USER_PROFILE_BUFFER_TOO_SHORT UINT32_C(0x8096000a)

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
    if (!k->a[1])
        return USER_PROFILE_PARAMETER;
    if (!k->a[2])
        return USER_PROFILE_BUFFER_TOO_SHORT;
    if (k->a[2] < sizeof local_profile.name)
        rl_orbis_stop("orbis-user-profile", "%s: unsupported name buffer length %" PRIu64, api, k->a[2]);
    size_t size = k->a[2] == sizeof local_profile.name ? sizeof local_profile.name : strlen(local_profile.name) + 1;
    write_profile_value(k->a[1], local_profile.name, size, api);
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

/** @brief Accept only the observed PS5 preset record and refusal cases.
 * obSCEne de5efc406319ade18df00654025494804405a7fb (MIT OR Apache-2.0),
 * report-20261013-172400.log:2981-2984,11959-11969: initialized local user,
 * leading little-endian 0x28 and zero payload returned zero with no changed bytes.
 * Field meanings, actual store scope and version layout are not established.
 */
uint64_t h_sceUserServiceGetGamePresets(rl_orbis_call *k)
{
    const char *api = "sceUserServiceGetGamePresets";
    const uint32_t user = (uint32_t)k->a[0];
    const uint64_t addr = k->a[1];
    const bool local = user == RL_ORBIS_LOCAL_USER_ID;
    uint8_t header[8], record[0x40];
    if (!rl_orbis_user_service_initialized())
        rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "preset client state is not verified");
    if (local && !addr)
        return USER_PROFILE_PARAMETER;
    if (!rl_orbis_guest_accessible(addr, sizeof header, RL_VM_R) || !rl_orbis_read(addr, header, sizeof header))
        rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "preset header is not readable");
    for (size_t i = 1; i < sizeof header; ++i)
        if (header[i])
            rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "preset header is not verified");
    size_t size;
    uint8_t fill;
    uint32_t result;
    if (local && header[0] == 0x28) {
        size = 0x28;
        fill = 0;
        result = 0;
    } else if ((local && (header[0] == 0 || header[0] == 0x40)) ||
               ((local || user == 0 || user == UINT32_MAX) && header[0] == 0x30)) {
        size = header[0] == 0x40 ? 0x40 : 0x30;
        fill = 0xcc;
        result = USER_PROFILE_NOT_LOGGED_IN;
    } else {
        rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "preset user and header combination is not verified");
    }
    if (!rl_orbis_guest_accessible(addr, size, RL_VM_R | RL_VM_W) || !rl_orbis_read(addr, record, size))
        rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "preset record is not readable and writable");
    for (size_t i = 0; i < size; ++i)
        if (record[i] != (i < sizeof header ? header[i] : fill))
            rl_orbis_stop_import_args(k->a, "orbis-user-profile", api, "preset payload is not verified");
    return result;
}
