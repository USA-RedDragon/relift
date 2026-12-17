/**
 * @file input_record.c
 * @brief Input recording: what every port control read each guest frame, written as an input script
 * (input_script.c), so a recording plays back with RELIFT_INPUT_SCRIPT=@<file> and can be edited by hand.
 *
 * `debug.input_record=<file>` (RELIFT_INPUT_RECORD) starts at the first guest frame the input script counts. Each
 * control that is not at rest becomes a step `<frame>+<frames>:<port>.<control>=<value>` covering the frames it held
 * that value (axes to 3 decimals); a step is written when the control changes, so the file is in order of start
 * frame. Programs (mods) add notes, `#<frame> <tag> <text>` lines, with relift_record_note: the state a replay must
 * reach at that frame (a game's player position, camera), which a playback hands back with relift_record_expected.
 */
#include "core.h"

#include <relift/finish.h>
#include <relift/mods.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

#include <math.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REC_CONTROLS_MAX 256u

typedef struct held {
    rl_control_ref ref;
    float value;
    uint64_t since;
} held;

static struct {
    pthread_mutex_t lock;
    bool tried;
    FILE *f;
    char path[512];
    held h[REC_CONTROLS_MAX];
    uint32_t n;
    uint64_t frame;
    bool started;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER };


/** @brief A value as a script writes it: 1 for a pressed button, an axis to 3 decimals. */
static float rounded(float v) { return roundf(v * 1000.0f) / 1000.0f; }

static void write_step_locked(const held *h, uint64_t end)
{
    uint32_t pi = h->ref >> 16, ci = h->ref & 0xffffu;
    const char *port = rl_ports_id(pi);
    const char *control = port ? rl_ports_control_id(port, ci) : NULL;
    if (!port || !control || end <= h->since)
        return;
    fprintf(g.f, "%llu+%llu:%s.%s=%g\n", (unsigned long long)h->since, (unsigned long long)(end - h->since), port,
            control, (double)h->value);
}

/** @brief Opens the recording at the first frame: false while it is off. Lock held. */
static bool open_locked(void)
{
    if (g.f)
        return true;
    if (g.tried)
        return false;
    /* Even disabled or rejected attempts belong to this run only. */
    if (!rl_at_runtime_finish(rl_input_record_stop))
        return false;
    g.tried = true;
    const char *p = rl_setting_str("debug.input_record");
    if (!p || !*p)
        return false;
    const char *script = getenv("RELIFT_INPUT_SCRIPT");
    if (script && script[0] == '@' && !strcmp(script + 1, p)) {
        rl_log(RL_LOG_ERROR, "input", "debug.input_record %s is the file the input script plays: not recorded", p);
        return false;
    }
    g.f = fopen(p, "w");
    if (!g.f) {
        rl_log(RL_LOG_ERROR, "input", "debug.input_record %s cannot be written: not recorded", p);
        return false;
    }
    snprintf(g.path, sizeof g.path, "%s", p);
    fprintf(g.f, "# relift input recording\n");
    rl_log(RL_LOG_INFO, "input", "input recording: writing %s", p);
    return true;
}

void rl_input_record_frame(uint64_t frame)
{
    pthread_mutex_lock(&g.lock);
    if (!open_locked()) {
        pthread_mutex_unlock(&g.lock);
        return;
    }
    g.frame = frame;
    g.started = true;
    uint32_t np = rl_ports_count();
    for (uint32_t pi = 0; pi < np; pi++) {
        const char *port = rl_ports_id(pi);
        if (!port || !strcmp(port, RL_TOUCHPAD_PORT))
            continue;
        uint32_t nc = rl_ports_control_count(port);
        for (uint32_t ci = 0; ci < nc; ci++) {
            rl_control_ref ref = (pi << 16) | ci;
            float v = rounded(rl_ports_read(ref));
            held *h = NULL;
            for (uint32_t i = 0; i < g.n && !h; i++)
                if (g.h[i].ref == ref)
                    h = &g.h[i];
            if (h && h->value == v)
                continue;
            if (h) {
                write_step_locked(h, frame);
                if (v == 0.0f) {
                    *h = g.h[--g.n];
                    continue;
                }
                h->value = v, h->since = frame;
            } else if (v != 0.0f && g.n < REC_CONTROLS_MAX) {
                g.h[g.n++] = (held){ ref, v, frame };
            }
        }
    }
    fflush(g.f);
    pthread_mutex_unlock(&g.lock);
}

void rl_input_record_stop(void)
{
    pthread_mutex_lock(&g.lock);
    if (g.f) {
        for (uint32_t i = 0; i < g.n; i++)
            write_step_locked(&g.h[i], g.frame + 1);
        fclose(g.f);
        rl_log(RL_LOG_INFO, "input", "input recording: %s ends at frame %llu", g.path, (unsigned long long)g.frame);
    }
    g.f = NULL;
    g.n = 0;
    g.tried = false;
    g.started = false;
    pthread_mutex_unlock(&g.lock);
}

bool relift_recording(void)
{
    pthread_mutex_lock(&g.lock);
    bool on = g.f != NULL;
    pthread_mutex_unlock(&g.lock);
    return on;
}

void relift_record_note(const char *tag, const char *fmt, ...)
{
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    for (char *p = text; *p; p++)
        if (*p == '\n' || *p == '\r' || *p == ',')
            *p = ' ';
    pthread_mutex_lock(&g.lock);
    if (g.f && g.started && tag && *tag && !strpbrk(tag, " \n,"))
        fprintf(g.f, "#%llu %s %s\n", (unsigned long long)g.frame, tag, text);
    pthread_mutex_unlock(&g.lock);
}
