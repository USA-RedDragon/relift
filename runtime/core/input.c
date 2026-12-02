/**
 * @file input.c
 * @brief Host input snapshots: the source function and the published snapshot.
 */
#include <relift/input.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

#include "core.h"

#include <pthread.h>
#include <string.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_input_source_fn *g_fn;
static void *g_user;
static rl_input_snapshot g_last;
static bool g_have_last;

void rl_input_set_source(rl_input_source_fn *fn, void *user)
{
    pthread_mutex_lock(&g_lock);
    g_fn = fn;
    g_user = user;
    pthread_mutex_unlock(&g_lock);
}

void rl_input_publish(const rl_input_snapshot *s)
{
    pthread_mutex_lock(&g_lock);
    g_last = *s;
    g_have_last = true;
    pthread_mutex_unlock(&g_lock);
}

void rl_input_sample(rl_input_snapshot *out)
{
    pthread_mutex_lock(&g_lock);
    rl_input_source_fn *fn = g_fn;
    void *user = g_user;
    if (!fn) {
        if (g_have_last) {
            *out = g_last;
        } else {
            memset(out, 0, sizeof *out);
            out->pads[0].connected = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (fn) {
        memset(out, 0, sizeof *out);
        fn(user, out);
    }
    rl_touchpad_fill(out->touch_pad, RL_INPUT_TOUCH_PAD);
    rl_ports_script_keys(out->keys);
}

static uint64_t g_host[RL_INPUT_HOST_KINDS];

void rl_input_host_event(enum rl_input_host_kind kind)
{
    static const char *const names[RL_INPUT_HOST_KINDS] = {"key", "mouse", "gamepad", "touch"};
    if ((unsigned)kind >= RL_INPUT_HOST_KINDS)
        return;
    uint64_t before = 0;
    for (int i = 0; i < RL_INPUT_HOST_KINDS; i++)
        before += __atomic_load_n(&g_host[i], __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_host[kind], 1, __ATOMIC_RELAXED);
    if (!before)
        rl_log(RL_LOG_INFO, "input", "host input: first event (%s); this run has manual input", names[kind]);
}

uint64_t rl_input_host_events(enum rl_input_host_kind kind)
{
    if ((unsigned)kind < RL_INPUT_HOST_KINDS)
        return __atomic_load_n(&g_host[kind], __ATOMIC_RELAXED);
    uint64_t n = 0;
    for (int i = 0; i < RL_INPUT_HOST_KINDS; i++)
        n += __atomic_load_n(&g_host[i], __ATOMIC_RELAXED);
    return n;
}

static const char *const g_family_names[RL_FAMILY_COUNT] = {"keyboard",     "xbox",  "playstation4",
                                                            "playstation5", "switch", "steam"};

static const char *const g_prompt_choices[] = {"auto",         "keyboard", "xbox",  "playstation4",
                                               "playstation5", "switch",   "steam"};
static const char *const g_prompt_labels[] = {"Automatic",     "Keyboard",        "Xbox", "PlayStation 4",
                                              "PlayStation 5", "Nintendo Switch", "Steam"};

static const rl_setting_def g_input_defs[] = {
    { .key = "input.prompts",
      .type = RL_SETTING_ENUM,
      .label = "Button prompts",
      .description = "Which controller's buttons a game's prompts show: auto follows the gamepad in use (the keyboard's "
                     "with none)",
      .apply = RL_APPLY_LIVE,
      .choices = g_prompt_choices,
      .nchoices = 7,
      .page = "Controls",
      .order = 100,
      .help = "Which controller's buttons the game shows",
      .choice_labels = g_prompt_labels },
};

void rl_input_declare(void) { rl_settings_declare(g_input_defs, sizeof g_input_defs / sizeof g_input_defs[0]); }

const char *rl_input_family_name(unsigned family) { return family < RL_FAMILY_COUNT ? g_family_names[family] : "unknown"; }

static unsigned g_family_last = RL_FAMILY_COUNT;
static uint32_t g_family_serial;
/** @brief The family of the device that sent the last real input; RL_FAMILY_COUNT until the first answer or input. */
static unsigned g_family_used = RL_FAMILY_COUNT;

unsigned rl_input_use_family(enum rl_input_use use, unsigned family, int32_t value)
{
    switch (use) {
    case RL_INPUT_USE_KEY:
    case RL_INPUT_USE_MOUSE_BUTTON:
        return RL_FAMILY_KEYBOARD;
    case RL_INPUT_USE_PAD_AXIS:
        if (value > -RL_INPUT_USE_DEADZONE && value < RL_INPUT_USE_DEADZONE)
            return RL_FAMILY_COUNT;
        /* fallthrough */
    case RL_INPUT_USE_PAD_BUTTON:
        return family > RL_FAMILY_KEYBOARD && family < RL_FAMILY_COUNT ? family : RL_FAMILY_XBOX;
    default:
        return RL_FAMILY_COUNT;
    }
}

void rl_input_used(enum rl_input_use use, unsigned family, int32_t value)
{
    unsigned f = rl_input_use_family(use, family, value);
    if (f < RL_FAMILY_COUNT)
        __atomic_store_n(&g_family_used, f, __ATOMIC_RELAXED);
}

void rl_input_use_reset(void) { __atomic_store_n(&g_family_used, RL_FAMILY_COUNT, __ATOMIC_RELAXED); }

unsigned rl_input_family(void)
{
    uint32_t forced = rl_setting_enum("input.prompts");
    unsigned f = RL_FAMILY_KEYBOARD;
    if (forced >= 1 && forced <= RL_FAMILY_COUNT) {
        f = forced - 1;
    } else if ((f = __atomic_load_n(&g_family_used, __ATOMIC_RELAXED)) >= RL_FAMILY_COUNT) {
        /* No input yet: the first connected pad with a family, else the keyboard, kept until a device is used, so a
           pad that connects later changes nothing until it sends input. */
        f = RL_FAMILY_KEYBOARD;
        rl_input_snapshot s;
        rl_input_sample(&s);
        for (int i = 0; i < RL_INPUT_PADS; i++)
            if (s.pads[i].connected && s.pads[i].family > 0 && s.pads[i].family < RL_FAMILY_COUNT) {
                f = s.pads[i].family;
                break;
            }
        unsigned none = RL_FAMILY_COUNT;
        if (!__atomic_compare_exchange_n(&g_family_used, &none, f, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            f = none;
    }
    if (__atomic_exchange_n(&g_family_last, f, __ATOMIC_RELAXED) != f)
        __atomic_add_fetch(&g_family_serial, 1, __ATOMIC_RELAXED);
    return f;
}

uint32_t rl_input_family_serial(void)
{
    (void)rl_input_family();
    return __atomic_load_n(&g_family_serial, __ATOMIC_RELAXED);
}
