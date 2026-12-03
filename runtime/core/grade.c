/**
 * @file grade.c
 * @brief Which grade the picture pipeline applies now (relift/grade.h): the one a mod asked for within the last 30
 * guest frames, else the player's built-in look.
 */
#include "grade_int.h"

#include "core.h"

#include <relift/frame.h>
#include <relift/grade.h>
#include <relift/settings.h>

#include <string.h>

#define ASK_FRAMES 30u

static rl_grade g_ask;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_asked_at;
static bool g_have;

void rl_grade_ask(const rl_grade *g)
{
    uint64_t now = rl_frame_count();
    pthread_mutex_lock(&g_lock);
    g_ask = *g;
    g_asked_at = now;
    g_have = true;
    pthread_mutex_unlock(&g_lock);
}

void rl_grade_drop(void)
{
    pthread_mutex_lock(&g_lock);
    g_have = false;
    pthread_mutex_unlock(&g_lock);
}

bool rl_grade_asked(void)
{
    uint64_t now = rl_frame_count();
    pthread_mutex_lock(&g_lock);
    bool asked = g_have && !(now > g_asked_at && now - g_asked_at > ASK_FRAMES);
    pthread_mutex_unlock(&g_lock);
    return asked;
}

static bool is_neutral(const rl_grade *g)
{
    rl_grade n;
    rl_grade_neutral(&n);
    return !memcmp(g, &n, sizeof n);
}

bool rl_grade_current(rl_grade *out)
{
    uint64_t now = rl_frame_count();
    pthread_mutex_lock(&g_lock);
    bool asked = g_have && !(now > g_asked_at && now - g_asked_at > ASK_FRAMES);
    if (asked)
        *out = g_ask;
    pthread_mutex_unlock(&g_lock);
    if (asked)
        return !is_neutral(out);
    rl_grade_neutral(out);
    switch (rl_setting_enum("picture.grade")) {
    case RL_GRADE_WARM:
        out->gain[0] = 1.04f;
        out->gain[2] = 0.94f;
        out->saturation = 1.12f;
        return true;
    case RL_GRADE_COOL:
        out->gain[0] = 0.95f;
        out->gain[2] = 1.04f;
        out->saturation = 0.88f;
        return true;
    default:
        return false;
    }
}

void rl_grade_pack(const rl_grade *g, float p[20])
{
    float v[20] = { g->exposure, g->levels[0], g->levels[1], g->contrast, g->lift[0], g->lift[1], g->lift[2],
                    g->saturation, g->gamma[0], g->gamma[1], g->gamma[2], g->vibrance, g->gain[0], g->gain[1],
                    g->gain[2], g->film, g->sharpness, 0, 0, 0 };
    memcpy(p, v, sizeof v);
}
