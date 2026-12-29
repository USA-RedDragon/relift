#include "orbis_int.h"
#include "hle_handlers.h"
#include "console_policy.h"
#include "relift/settings.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

static atomic_bool notice_auto_set_disabled;
static atomic_bool notice_explicitly_set;
static atomic_bool safe_area_logged;

void rl_orbis_system_service_reset(void)
{
    atomic_store(&notice_auto_set_disabled, false);
    atomic_store(&notice_explicitly_set, false);
    atomic_store(&safe_area_logged, false);
}

/** @brief PS5 int(void), measured zero: obSCEne (MIT OR Apache-2.0),
 * 7dd902890d1d654380aa03cc13347da0d1fad60e, wave2_checks.inc:4967,5120-5135;
 * report-20261017-gt04.log:1234. Relift does not automatically set the flag.
 */
uint64_t h_sceSystemServiceDisableNoticeScreenSkipFlagAutoSet(rl_orbis_call *k)
{
    (void)k;
    atomic_store(&notice_auto_set_disabled, true);
    return 0;
}

#define RL_ORBIS_SYSTEM_SERVICE_NO_EVENT UINT32_C(0x80a10004)
#define RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM UINT32_C(0x80a10003)

/** @brief Match a locale using Kyty (MIT), 1d43b81773e17a4779e9317d4c1acdf1f08aa0d9,
 * source/emulator/src/Libs/LibSystemService.cpp:27-56 (PS4-era code table, not a PS5 census).
 * Relift policy chooses the regional fallbacks. PS5 language selector and one result:
 * obSCEne de5efc406319ade18df00654025494804405a7fb, report-20261013-172400.log:9578-9581.
 */
static int32_t locale_language(const char *locale)
{
    static const char *const base[] = {
        "ja", "en", "fr", "es", "de", "it", "nl", "pt", "ru", "ko", "zh-hant", "zh",
        "fi", "sv", "da", "nb", "pl", "pt-br", "en-gb", "tr", "es-419", "ar", "fr-ca",
        "cs", "hu", "el", "ro", "th", "vi", "id",
    };
    if (!locale || !*locale)
        return rl_orbis_console_defaults.language;
    char tag[48];
    size_t n = 0;
    for (; n + 1 < sizeof tag && locale[n] && locale[n] != '.' && locale[n] != '@'; n++)
        tag[n] = locale[n] == '_' ? '-' : (char)tolower((unsigned char)locale[n]);
    tag[n] = 0;
    static const struct { const char *tag; int32_t code; } aliases[] = {
        { "zh-tw", 10 }, { "zh-hk", 10 }, { "zh-mo", 10 }, { "zh-hans", 11 },
        { "americanenglish", 1 }, { "britishenglish", 18 }, { "no", 15 }, { "nn", 15 },
        { "es-ar", 20 }, { "es-bo", 20 }, { "es-br", 20 }, { "es-bz", 20 }, { "es-cl", 20 },
        { "es-co", 20 }, { "es-cr", 20 }, { "es-cu", 20 }, { "es-do", 20 }, { "es-ec", 20 },
        { "es-gt", 20 }, { "es-hn", 20 }, { "es-mx", 20 }, { "es-ni", 20 }, { "es-pa", 20 },
        { "es-pe", 20 }, { "es-pr", 20 }, { "es-py", 20 }, { "es-sv", 20 }, { "es-us", 20 },
        { "es-uy", 20 }, { "es-ve", 20 },
    };
    for (;;) {
        for (size_t i = 0; i < sizeof base / sizeof base[0]; i++)
            if (!strcmp(tag, base[i]))
                return (int32_t)i;
        for (size_t i = 0; i < sizeof aliases / sizeof aliases[0]; i++)
            if (!strcmp(tag, aliases[i].tag))
                return aliases[i].code;
        char *suffix = strrchr(tag, '-');
        if (!suffix)
            break;
        *suffix = 0;
    }
    return rl_orbis_console_defaults.language;
}

/** @brief Relift policy: prefer the configured language, then the host locale. */
static int32_t system_language(void)
{
    const char *locale = rl_setting_str("language");
    static const char *const environment[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (size_t i = 0; i < sizeof environment / sizeof environment[0] && (!locale || !*locale); i++)
        locale = getenv(environment[i]);
    return locale_language(locale);
}

/** @brief Relift policy: mirror active daylight saving time when the host reports it. */
static int32_t system_summer_time(void)
{
    const time_t now = time(NULL);
    struct tm local;
#ifdef _WIN32
    const bool valid = localtime_s(&local, &now) == 0;
#else
    const bool valid = localtime_r(&now, &local) != NULL;
#endif
    if (now == (time_t)-1 || !valid || local.tm_isdst < 0)
        return rl_orbis_console_defaults.summer_time;
    return local.tm_isdst > 0;
}

/** @brief Selectors 1, 2, 3 and 5: Kyty (MIT) 1d43b81773e17a4779e9317d4c1acdf1f08aa0d9,
 * LibSystemService.cpp:18-22,58-63,113-117 (PS4-era meanings and date/time codes).
 * PS5 observations: obSCEne de5efc406319ade18df00654025494804405a7fb,
 * os.c:2430-2442 and report-20261013-172400.log:9578-9596 (status and 32-bit outputs).
 */
uint64_t h_sceSystemServiceParamGetInt(rl_orbis_call *k)
{
    const uint32_t selector = (uint32_t)k->a[0];
    if (!rl_orbis_ps5_space()) {
        if ((selector != 1 && selector != 1000) || !k->a[1])
            rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceParamGetInt", "unmeasured PS4 query");
    } else if ((selector == 1 && !k->a[1]) ||
        ((selector == 1000 || selector == 1001 || selector == INT32_MAX) &&
         k->a[1] && rl_orbis_guest_accessible(k->a[1], sizeof(int32_t), RL_VM_W)))
        return RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM;
    const char *api = "sceSystemServiceParamGetInt";
    int32_t value;
    switch (selector) {
    case 1: value = system_language(); break;
    case 1000: value = 1; break;
    case 2: value = rl_orbis_console_defaults.date_format; break;
    case 3: value = rl_orbis_console_defaults.time_format; break;
    case 5: value = system_summer_time(); break;
    default: rl_orbis_stop_import_args(k->a, "orbis-system-service", api, "selector result is not modeled");
    }
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof value, RL_VM_W) ||
        !rl_orbis_write(k->a[1], &value, sizeof value))
        rl_orbis_stop_import_args(k->a, "orbis-system-service", api, "parameter output is not writable");
    return 0;
}

uint64_t h_sceSystemServicePowerTick(rl_orbis_call *k)
{
    (void)k;
    return 0;
}

uint64_t h_sceSystemServiceGetDisplaySafeAreaInfo(rl_orbis_call *k)
{
    const uint64_t addr = k->a[0];
    if (!addr && !rl_orbis_ps5_space())
        rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceGetDisplaySafeAreaInfo", "unmeasured PS4 null output");
    if (!addr)
        return RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM;
    const float ratio = 1.0f;
    uint8_t reserved[128];
    if (!rl_orbis_guest_accessible(addr, sizeof ratio + sizeof reserved, RL_VM_W) ||
        !rl_orbis_write(addr, &ratio, sizeof ratio))
        rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceGetDisplaySafeAreaInfo",
                                  "display safe area record is not writable");
    if (!atomic_load(&safe_area_logged) && rl_orbis_guest_accessible(addr + sizeof ratio, sizeof reserved, RL_VM_R) &&
        rl_orbis_read(addr + sizeof ratio, reserved, sizeof reserved)) {
        for (size_t i = 0; i < sizeof reserved; ++i)
            if (reserved[i]) {
                if (!atomic_exchange(&safe_area_logged, true))
                    rl_log(RL_LOG_INFO, "orbis", "sceSystemServiceGetDisplaySafeAreaInfo: nonzero reserved bytes preserved");
                break;
            }
    }
    return 0;
}

uint64_t h_sceSystemServiceGetHdrToneMapLuminance(rl_orbis_call *k)
{
    for (size_t i = 0; i < 6; ++i)
        if (k->a[i])
            rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceGetHdrToneMapLuminance",
                                      "HDR display luminance is not modeled");
    return RL_ORBIS_SYSTEM_SERVICE_INVALID_PARAM;
}

/** @brief PS5 int(void), measured zero: obSCEne (MIT OR Apache-2.0),
 * 7dd902890d1d654380aa03cc13347da0d1fad60e, wave2_checks.inc:5018-5022;
 * report-20261017-gt04.log:1232. Relift has no console splash to hide.
 */
uint64_t h_sceSystemServiceHideSplashScreen(rl_orbis_call *k)
{
    (void)k;
    return 0;
}

/** @brief PS5 32-bit input: obSCEne (MIT OR Apache-2.0),
 * 7dd902890d1d654380aa03cc13347da0d1fad60e, wave2_checks.inc:4966,5137-5190;
 * report-20261017-gt04.log:1236-1247. Inputs zero and one return zero and
 * both read back as one after the setter. The input's meaning is unverified.
 */
uint64_t h_sceSystemServiceSetNoticeScreenSkipFlag(rl_orbis_call *k)
{
    if ((uint32_t)k->a[0] > 1)
        rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceSetNoticeScreenSkipFlag",
                                  "notice flag setter value is not verified");
    atomic_store(&notice_explicitly_set, true);
    return 0;
}

/** @brief One-byte PS5 output: obSCEne de5efc406319ade18df00654025494804405a7fb
 * (MIT OR Apache-2.0), os.c:2234-2259 and report-20261013-172400.log:9554-9558.
 */
uint64_t h_sceSystemServiceGetNoticeScreenSkipFlag(rl_orbis_call *k)
{
    const uint8_t flag = atomic_load(&notice_explicitly_set) ? 1 : rl_orbis_console_defaults.notice_skip;
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof flag, RL_VM_W) ||
        !rl_orbis_write(k->a[0], &flag, sizeof flag))
        rl_orbis_stop_import_args(k->a, "orbis-system-service", "sceSystemServiceGetNoticeScreenSkipFlag",
                                  "notice flag output is not writable");
    return 0;
}

uint64_t h_sceSystemServiceReceiveEvent(rl_orbis_call *k)
{
    (void)k;
    return RL_ORBIS_SYSTEM_SERVICE_NO_EVENT;
}

uint64_t h_sceSystemServiceGetStatus(rl_orbis_call *k)
{
    const uint8_t foreground[136] = { 0 };
    const uint64_t addr = k->a[0];
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof foreground, RL_VM_W) ||
        !rl_orbis_write(addr, foreground, sizeof foreground))
        rl_orbis_stop("orbis-system-service", "sceSystemServiceGetStatus: unwritable status output");
    return 0;
}
