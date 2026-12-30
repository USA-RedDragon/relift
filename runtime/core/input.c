/**
 * @file input.c
 * @brief Host input snapshots: the source function and the published snapshot.
 */
#include <relift/input.h>
#include <relift/mouse.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

#include "core.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_input_source_fn *g_fn;
static void *g_user;
static rl_input_snapshot g_last;
static bool g_have_last;

void rl_input_set_source(rl_input_source_fn *fn, void *user)
{
    pthread_mutex_lock(&g_lock);
    if (g_fn != fn || g_user != user)
        rl_mouse_hid_clear();
    g_fn = fn;
    g_user = user;
    pthread_mutex_unlock(&g_lock);
}

static pthread_mutex_t g_publish_lock = PTHREAD_MUTEX_INITIALIZER;
static rl_input_observer_fn *g_observer;

void rl_input_set_observer(rl_input_observer_fn *fn)
{
    pthread_mutex_lock(&g_publish_lock);
    g_observer = fn;
    pthread_mutex_unlock(&g_publish_lock);
}

static void finish_sample(rl_input_snapshot *out);

static void publish(const rl_input_snapshot *s, const uint64_t *generation)
{
    pthread_mutex_lock(&g_publish_lock);
    pthread_mutex_lock(&g_lock);
    const bool active = !g_fn;
    if (active)
        rl_mouse_hid_publish(&s->pointer, generation);
    g_last = *s;
    g_have_last = true;
    pthread_mutex_unlock(&g_lock);
    if (active && g_observer) {
        rl_input_snapshot sample = *s;
        finish_sample(&sample);
        g_observer(&sample);
    }
    pthread_mutex_unlock(&g_publish_lock);
}

void rl_input_publish(const rl_input_snapshot *s) { publish(s, NULL); }

void rl_input_publish_mouse(const rl_input_snapshot *s, uint64_t generation) { publish(s, &generation); }

static void published_locked(rl_input_snapshot *out)
{
    if (g_have_last) {
        *out = g_last;
    } else {
        memset(out, 0, sizeof *out);
        out->pads[0].connected = true;
    }
}

static void finish_sample(rl_input_snapshot *out)
{
    rl_input_dead_zone(out);
    rl_touchpad_fill(out->touch_pad, RL_INPUT_TOUCH_PAD);
    rl_ports_script_keys(out->keys);
}

void rl_input_sample(rl_input_snapshot *out)
{
    pthread_mutex_lock(&g_lock);
    rl_input_source_fn *fn = g_fn;
    void *user = g_user;
    if (!fn)
        published_locked(out);
    pthread_mutex_unlock(&g_lock);
    if (fn) {
        memset(out, 0, sizeof *out);
        fn(user, out);
    }
    finish_sample(out);
}

void rl_input_hid_prepare(rl_input_hid_source *source)
{
    pthread_mutex_lock(&g_lock);
    rl_input_source_fn *fn = g_fn;
    void *user = g_user;
    source->present = fn != NULL;
    if (fn)
        rl_mouse_hid_requested(&source->generation);
    pthread_mutex_unlock(&g_lock);
    if (fn) {
        memset(&source->input, 0, sizeof source->input);
        fn(user, &source->input);
    }
}

bool rl_input_hid_snapshot(const rl_input_hid_source *source, bool consume, rl_input_snapshot *input,
                           rl_mouse_hid_state *mouse)
{
    /* Same lock order as publish. A callback may have changed sources (even
       away and back), so never attribute its result to a later generation. */
    pthread_mutex_lock(&g_lock);
    if (source->present != (g_fn != NULL)) {
        pthread_mutex_unlock(&g_lock);
        return false;
    }
    if (source->present)
        *input = source->input;
    else
        published_locked(input);
    *mouse = rl_mouse_hid_snapshot(&input->pointer, source->present, consume);
    pthread_mutex_unlock(&g_lock);
    if (source->present && source->generation != mouse->generation)
        return false;
    finish_sample(input);
    return true;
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

static const char *const g_measure_choices[] = { "Measure" };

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
    { .key = "input.left_stick_dead_zone",
      .type = RL_SETTING_INT,
      .label = "Left stick dead zone",
      .description = "How far in percent the left stick moves from center, in any direction, before the game sees it "
                     "(the stick read as a pair, so it does not snap to an axis); 0 leaves it as the controller reports "
                     "it. The game's own dead zone still follows",
      .apply = RL_APPLY_LIVE,
      .min_int = 0,
      .max_int = 50,
      .step_int = 1,
      .page = "Controls",
      .order = 110,
      .help = "Raise it if the left stick drifts" },
    { .key = "input.right_stick_dead_zone",
      .type = RL_SETTING_INT,
      .label = "Right stick dead zone",
      .description = "How far in percent the right stick moves from center, in any direction, before the game sees it "
                     "(the stick read as a pair, so it does not snap to an axis); 0 leaves it as the controller reports "
                     "it. The game's own dead zone still follows",
      .apply = RL_APPLY_LIVE,
      .min_int = 0,
      .max_int = 50,
      .step_int = 1,
      .page = "Controls",
      .order = 111,
      .help = "Raise it if the right stick drifts" },
    { .key = "input.measure_dead_zones",
      .type = RL_SETTING_ACTION,
      .label = "Measure stick dead zones",
      .description = "Press it, move both sticks all the way around for 3 seconds, then let go and keep your hands off "
                     "for 2 seconds: each stick's dead zone is set just past where it rests",
      .apply = RL_APPLY_LIVE,
      .choices = g_measure_choices,
      .nchoices = 1,
      .page = "Controls",
      .order = 112,
      .help = "Move both sticks around, then let go" },
    { .key = "input.pad_background",
      .type = RL_SETTING_BOOL,
      .label = "Controller in background",
      .description = "Controllers play the game while another window has the focus (streaming, a second screen); the "
                     "keyboard and mouse still need the game's window",
      .apply = RL_APPLY_LIVE,
      .page = "Controls",
      .order = 120,
      .hosts = RL_HOST_DESKTOP,
      .help = "Controllers play the game behind other windows" },
    { .key = "input.menu",
      .type = RL_SETTING_BINDING,
      .label = "Additional menu bindings",
      .description = "Additional shortcuts for opening the menu; join inputs with & and add a hold such as @250ms",
      .apply = RL_APPLY_LIVE,
      .def_str = "",
      .scope = RL_SCOPE_DEVICE,
      .audience = RL_AUDIENCE_DEBUG },
};

/** @brief A stick's x and y with a dead zone of percent applied as a circle: both 0 inside it, as they are outside. */
static void dead_zone(int16_t *x, int16_t *y, int64_t percent)
{
    if (percent <= 0)
        return;
    int64_t a = *x < -32767 ? -32767 : *x, b = *y < -32767 ? -32767 : *y, t = 32767 * percent / 100;
    if (a * a + b * b <= t * t)
        *x = *y = 0;
}

void rl_input_dead_zone(rl_input_snapshot *s)
{
    int64_t l = rl_setting_int("input.left_stick_dead_zone"), r = rl_setting_int("input.right_stick_dead_zone");
    for (int i = 0; (l > 0 || r > 0) && i < RL_INPUT_PADS; i++) {
        dead_zone(&s->pads[i].lx, &s->pads[i].ly, l);
        dead_zone(&s->pads[i].rx, &s->pads[i].ry, r);
    }
}

/** @brief The measure step (rl_input_measure_begin): when it started (0: none), each stick's farthest resting point. */
static struct {
    pthread_mutex_t lock;
    uint64_t start;
    int64_t rest2[2];
    int64_t left, right;
    bool resting, done;
} g_measure = { .lock = PTHREAD_MUTEX_INITIALIZER };

void rl_input_measure_begin(uint64_t now_ns)
{
    pthread_mutex_lock(&g_measure.lock);
    g_measure.start = now_ns ? now_ns : 1;
    g_measure.rest2[0] = g_measure.rest2[1] = 0;
    g_measure.resting = g_measure.done = false;
    pthread_mutex_unlock(&g_measure.lock);
}

/** @brief A dead zone in percent just past a resting point of squared magnitude r2: its percent rounded up, plus 2. */
static int64_t zone_past(int64_t r2)
{
    if (r2 <= 0)
        return 0;
    int64_t p = 0;
    while (p < 50 && (32767 * p / 100) * (32767 * p / 100) < r2)
        p++;
    return p + 2 > 50 ? 50 : p + 2;
}

static int64_t mag2(int16_t x, int16_t y)
{
    int64_t a = x < -32767 ? -32767 : x, b = y < -32767 ? -32767 : y;
    return a * a + b * b;
}

bool rl_input_measure_sample(const rl_input_snapshot *raw, uint64_t now_ns)
{
    if (!__atomic_load_n(&g_measure.start, __ATOMIC_RELAXED))
        return false;
    pthread_mutex_lock(&g_measure.lock);
    uint64_t t0 = g_measure.start;
    bool finish = false, prompt = false;
    if (t0 && now_ns >= t0 + RL_INPUT_MEASURE_NS) {
        finish = true;
        g_measure.start = 0;
        g_measure.left = zone_past(g_measure.rest2[0]);
        g_measure.right = zone_past(g_measure.rest2[1]);
        g_measure.done = true;
    } else if (t0 && now_ns >= t0 + RL_INPUT_MEASURE_MOVE_NS) {
        prompt = !g_measure.resting;
        g_measure.resting = true;
        for (int i = 0; i < RL_INPUT_PADS; i++) {
            const rl_input_pad *p = &raw->pads[i];
            if (!p->connected)
                continue;
            int64_t l = mag2(p->lx, p->ly), r = mag2(p->rx, p->ry);
            if (l > g_measure.rest2[0])
                g_measure.rest2[0] = l;
            if (r > g_measure.rest2[1])
                g_measure.rest2[1] = r;
        }
    }
    int64_t l = g_measure.left, r = g_measure.right;
    pthread_mutex_unlock(&g_measure.lock);
    if (finish) {
        char v[16];
        snprintf(v, sizeof v, "%lld", (long long)l);
        rl_settings_save("input.left_stick_dead_zone", v);
        snprintf(v, sizeof v, "%lld", (long long)r);
        rl_settings_save("input.right_stick_dead_zone", v);
        rl_log(RL_LOG_INFO, "input", "measured stick dead zones: left %lld%%, right %lld%%", (long long)l, (long long)r);
        char note[96];
        snprintf(note, sizeof note, "Dead zones set: left stick %lld%%, right stick %lld%%", (long long)l, (long long)r);
        rl_touchpad_notice(note);
    }
    return prompt || finish;
}

bool rl_input_measuring(void) { return __atomic_load_n(&g_measure.start, __ATOMIC_RELAXED) != 0; }

void rl_input_measure_status(char *buf, size_t n)
{
    if (!buf || !n)
        return;
    pthread_mutex_lock(&g_measure.lock);
    uint64_t t0 = g_measure.start;
    if (t0 && !g_measure.resting)
        snprintf(buf, n, "Move both sticks all the way around");
    else if (t0)
        snprintf(buf, n, "Let go of both sticks");
    else if (g_measure.done)
        snprintf(buf, n, "Set: left %lld%%, right %lld%%", (long long)g_measure.left, (long long)g_measure.right);
    else
        snprintf(buf, n, "Measure");
    pthread_mutex_unlock(&g_measure.lock);
}

static void measure_watched(void *user, const char *key)
{
    (void)user;
    if (key && !strcmp(key, "input.measure_dead_zones"))
        rl_input_measure_begin(rl_clock_ns());
}

void rl_input_measure_watch(void) { rl_settings_watch(measure_watched, NULL); }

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
