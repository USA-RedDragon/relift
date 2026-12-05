/**
 * @file auto_tune.c
 * @brief Auto render resolution: see relift/auto_tune.h.
 */
#include "core.h"

#include <relift/auto_tune.h>
#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

float rl_auto_middle(float *v, int n)
{
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) {
            float t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

rl_auto_verdict rl_auto_tune_step(rl_auto_tune *t, float gpu_ms, float batches, float fps, float cap_fps, bool can_lighter,
                                  bool can_heavier)
{
    if (t->done || batches < RL_AUTO_PLAY_BATCHES || !(gpu_ms > 0) || !(fps > 0) || !(cap_fps > 0))
        return RL_AUTO_WAIT;
    t->gpu_ms[t->n] = gpu_ms;
    t->fps[t->n] = fps;
    if (++t->n < RL_AUTO_WINDOWS)
        return RL_AUTO_WAIT;
    float g = rl_auto_middle(t->gpu_ms, t->n), f = rl_auto_middle(t->fps, t->n), budget = 1000.0f / cap_fps;
    t->n = 0;
    t->gpu_mid = g;
    t->fps_mid = f;
    bool missed = f < cap_fps * 0.95f;
    if (missed && g > 0.9f * budget && can_lighter && t->steps < RL_AUTO_MAX_STEPS) {
        t->steps++;
        t->went_down = true;
        return RL_AUTO_LIGHTER;
    }
    if (missed && g < 0.9f * budget && g < 0.75f * (1000.0f / f)) {
        t->done = true;
        return RL_AUTO_CPU_BOUND;
    }
    if (!missed && g < 0.5f * budget && can_heavier && !t->went_down && t->steps < RL_AUTO_MAX_STEPS) {
        t->steps++;
        return RL_AUTO_HEAVIER;
    }
    t->done = true;
    return RL_AUTO_KEEP;
}

static rl_auto_tune g_tune;

void rl_auto_tune_reset(void) { memset(&g_tune, 0, sizeof g_tune); }

rl_auto_verdict rl_auto_tune_window(float gpu_ms, float batches, float fps)
{
    if (!rl_settings_def("video.auto_resolution") || !rl_setting_bool("video.auto_resolution"))
        return RL_AUTO_WAIT;
    rl_render_size sizes[16];
    size_t n = rl_render_sizes(sizes, 16);
    if (n < 2)
        return RL_AUTO_WAIT;
    uint32_t now = rl_render_resolution_lines();
    size_t at = 0;
    for (size_t i = 0; i < n; i++)
        if ((now ? now == sizes[i].lines : sizes[i].console))
            at = i;
    int64_t cap = rl_setting_int("video.frame_cap");
    rl_auto_verdict v = rl_auto_tune_step(&g_tune, gpu_ms, batches, fps, cap > 0 ? (float)cap : 60.0f, at + 1 < n, at > 0);
    if (v == RL_AUTO_LIGHTER || v == RL_AUTO_HEAVIER) {
        size_t to = v == RL_AUTO_LIGHTER ? at + 1 : at - 1;
        char val[16];
        snprintf(val, sizeof val, "%u", sizes[to].lines);
        rl_settings_set("video.render_resolution", val);
        rl_log(RL_LOG_INFO, "auto", "render resolution %s: %u lines (GPU %.1f ms and %.1f fps in the middle of %d windows)",
               v == RL_AUTO_LIGHTER ? "lowered" : "raised", sizes[to].lines, g_tune.gpu_mid, g_tune.fps_mid,
               RL_AUTO_WINDOWS);
    } else if (v != RL_AUTO_WAIT) {
        rl_log(RL_LOG_INFO, "auto", "render resolution kept: %s (GPU %.1f ms and %.1f fps)",
               v == RL_AUTO_CPU_BOUND ? "the CPU holds the frame rate" : "this PC holds it", g_tune.gpu_mid, g_tune.fps_mid);
    }
    return v;
}
