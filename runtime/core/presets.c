/**
 * @file presets.c
 * @brief Set up for a weak laptop (the action video.weak_laptop, on integrated graphics only): the settings that cost
 * least at once. The game's smallest render size with its own upscaler, the plain window scale without sharpening, no
 * edge smoothing, and on a game with a console mode the handheld one, which applies after a restart.
 */
#include <relift/settings.h>

#include "core.h"

#include <stdio.h>
#include <string.h>

/** @brief The action's key. */
#define WEAK_LAPTOP "video.weak_laptop"

/** @brief Saves key = val when the game has the setting. */
static void put(const char *key, const char *val)
{
    if (rl_settings_def(key))
        rl_settings_save(key, val);
}

void rl_presets_weak_laptop(void)
{
    rl_render_size sizes[16];
    size_t n = rl_render_sizes(sizes, 16);
    char lines[16] = "";
    if (n) {
        snprintf(lines, sizeof lines, "%u", sizes[n - 1].lines);
        put("video.render_resolution", lines);
    }
    put("picture.upscaler", "game");
    put("picture.filter", "default");
    put("picture.taa_sharpness", "0");
    put("picture.aa", "off");
    put("system.console_mode", "handheld");
    rl_log(RL_LOG_INFO, "settings", "set up for a weak laptop: render size %s, the game's own upscaler, no sharpening, "
           "no edge smoothing, handheld mode after a restart", n ? lines : "(the game has no list)");
}

static void watched(void *user, const char *key)
{
    (void)user;
    if (key && !strcmp(key, WEAK_LAPTOP))
        rl_presets_weak_laptop();
}

void rl_presets_start(void)
{
    static bool started;
    if (!__atomic_exchange_n(&started, true, __ATOMIC_ACQ_REL))
        rl_settings_watch(watched, NULL);
}
