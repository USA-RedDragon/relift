/** @file services.c
 * @brief Diagnostics and fixed configuration for a static cartridge.
 * No host filesystem is assumed. Stop reports go to the console rather
 * than a backtrace file; the host supplies the clock and media devices.
 */
#include "core.h"
#include <relift/settings.h>
#include <relift/finish.h>
#include <stdlib.h>
#include <string.h>

static bool headless;
static const rl_report_guest *report;

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[%s:%d] ", tag, level);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}

void rl_report_info(const char *key, const char *value) { rl_log(RL_LOG_INFO, key, "%s", value); }

void rl_report_module(const char *name, uint64_t addr, uint64_t size, const char *id)
{
    rl_log(RL_LOG_INFO, name, "base=%llx size=%llx %s", (unsigned long long)addr,
           (unsigned long long)size, id ? id : "");
}

void rl_report_set_guest(const rl_report_guest *g) { report = g; }

int rl_report_stop(rl_ctx *ctx, const char *kind, const char *why, const rl_miss_info *miss, char *path, size_t n)
{
    if (path && n)
        path[0] = 0;
    rl_log(RL_LOG_ERROR, kind, "%s", why);
    if (miss) {
        char region[128] = {0};
        if (report && report->where)
            report->where(miss->target, region, sizeof region);
        rl_log(RL_LOG_ERROR, kind, "target=%llx %s", (unsigned long long)miss->target, region);
    }
    const rl_cpu_desc *cpu = rl_core_cpu();
    if (ctx && cpu && cpu->describe) {
        char buf[256];
        cpu->describe(ctx, buf, sizeof buf);
        rl_log(RL_LOG_ERROR, kind, "%s", buf);
    }
    return -1;
}

void rl_settings_set_game(const char *id) { rl_report_info("game", id); }

int rl_settings_args(int argc, char *const *argv)
{
    for (int i = 1; i < argc; ++i)
        if (!strncmp(argv[i], "--relift-", 9)) {
            rl_log(RL_LOG_WARN, "settings", "no settings database: %s", argv[i]);
            return -1;
        }
    return 0;
}

rl_setting_status rl_settings_set(const char *key, const char *value)
{
    if (strcmp(key, "video") || strcmp(value, "headless"))
        return RL_SETTING_UNKNOWN;
    headless = true;
    return RL_SETTING_OK;
}

bool rl_cartridge_headless(void) { return headless; }

int rl_finish_main(int status) { return status; }
_Noreturn void rl_finish_exit(uint32_t code) { exit((int)code); }

const char *rl_setting_str(const char *key) { (void)key; return ""; }
const char *rl_settings_app(void) { return "relift"; }
bool rl_settings_user_dir(char *out, size_t n, const char *app)
{
    (void)out;
    (void)n;
    (void)app;
    return false;
}

int relift_info_main(void)
{
    printf("relift cartridge ABI %u, %zu-bit %s-endian\n", RL_ABI_VERSION, sizeof(void *) * 8, RL_HOST_BE ? "big" : "little");
    return 0;
}
