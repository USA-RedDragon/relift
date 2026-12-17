/**
 * @file mouse.c
 * @brief The mouse as a camera or stick: the look deflection and the motion a program takes.
 */
#include <relift/mouse.h>

#include <relift/override.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/textentry.h>
#include <relift/touchpad.h>

#include "core.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define TICK_NS INT64_C(10000000)
#define MAX_TICKS 10
#define WANT_NS INT64_C(1000000000)
#define LIVE_NS INT64_C(150000000)
#define PER_COUNT 0.03
#define LEAST_LENGTH 0.2
#define MOST_LENGTH 1.5
#define DECAY_RATE 0.30
#define LEAST_DECAY 0.20

static const char *const g_mode_choices[] = { "off", "stick", "delta" };
static const char *const g_mode_labels[] = { "Off", "As the right stick", "Turns the camera" };

static const rl_setting_def g_defs[] = {
    { .key = "input.mouse.mode",
      .type = RL_SETTING_ENUM,
      .label = "Mouse",
      .description = "What the mouse does: off leaves it out, stick turns its motion into the look deflection that "
                     "mouse:look_x and mouse:look_y bindings read, delta hands its motion to a program that turns "
                     "a camera itself",
      .apply = RL_APPLY_LIVE,
      .choices = g_mode_choices,
      .nchoices = 3,
      .page = "Controls",
      .order = 50,
      .help = "What moving the mouse does in the game",
      .choice_labels = g_mode_labels },
    { .key = "input.mouse.sensitivity",
      .type = RL_SETTING_FLOAT,
      .label = "Mouse sensitivity",
      .description = "How far the mouse's motion turns the camera, 1 being the default",
      .apply = RL_APPLY_LIVE,
      .def_float = 1.0,
      .min_float = 0.1,
      .max_float = 5.0,
      .step_float = 0.1,
      .page = "Controls",
      .order = 60,
      .help = "How far the mouse turns the camera" },
    { .key = "input.mouse.invert_x",
      .type = RL_SETTING_BOOL,
      .label = "Flip mouse left and right",
      .description = "Moving the mouse right turns left",
      .apply = RL_APPLY_LIVE,
      .page = "Controls",
      .order = 70 },
    { .key = "input.mouse.invert_y",
      .type = RL_SETTING_BOOL,
      .label = "Flip mouse up and down",
      .description = "Moving the mouse up looks down",
      .apply = RL_APPLY_LIVE,
      .page = "Controls",
      .order = 80 },
    { .key = "input.mouse.capture",
      .type = RL_SETTING_BOOL,
      .label = "Capture the mouse",
      .description = "A click in the window hides and holds the mouse while something reads its motion; Escape lets it go",
      .apply = RL_APPLY_LIVE,
      .def_int = 1,
      .page = "Controls",
      .order = 90,
      .hosts = RL_HOST_DESKTOP,
      .help = "A click hides and holds the mouse. Escape lets it go" },
};

static struct {
    pthread_mutex_t lock;
    bool captured;
    bool hid_active;
    bool hid_release; /* The host still holds a grab that the last native reader no longer needs. */
    uint64_t hid_generation;
    rl_input_pointer hid;
    double lx, ly;
    int64_t next_tick;
    int64_t dx, dy;
    int64_t taken_ns;
    bool taken;
    bool over;
    float px, py;
    uint32_t held;
    uint32_t pic_w, pic_h;
    uint32_t pressed;
    double wheel;
    int64_t pointed_ns;
    bool pointed;
    int64_t wheel_ns;
    bool wheel_read;
    /** @brief The input script points (rl_mouse_script_point): the host's pointer is not used. */
    bool scripted;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER };

void rl_mouse_declare(void) { rl_settings_declare(g_defs, sizeof g_defs / sizeof g_defs[0]); }

int rl_mouse_mode(void)
{
    uint32_t m = rl_setting_enum("input.mouse.mode");
    return m > RL_MOUSE_MODE_DELTA ? RL_MOUSE_MODE_OFF : (int)m;
}

double rl_mouse_sensitivity(void)
{
    double s = rl_setting_float("input.mouse.sensitivity");
    return s < 0.1 ? 0.1 : s > 5.0 ? 5.0 : s;
}

static void look_add(double ax, double ay);

void rl_mouse_motion(int32_t dx, int32_t dy)
{
    int mode = rl_mouse_mode();
    if (mode == RL_MOUSE_MODE_OFF || (!dx && !dy))
        return;
    double k = rl_mouse_sensitivity() * PER_COUNT;
    double sx = rl_setting_bool("input.mouse.invert_x") ? -1.0 : 1.0;
    double sy = rl_setting_bool("input.mouse.invert_y") ? 1.0 : -1.0;
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    if (g.captured) {
        bool live = g.taken && now - g.taken_ns < LIVE_NS;
        if (mode == RL_MOUSE_MODE_DELTA && live) {
            g.dx += dx;
            g.dy += dy;
        } else {
            look_add(sx * dx * k, sy * dy * k);
        }
    }
    pthread_mutex_unlock(&g.lock);
}

static void look_add(double ax, double ay)
{
    g.lx += ax;
    g.ly += ay;
    double len = hypot(g.lx, g.ly);
    if (len > 0 && len < LEAST_LENGTH) {
        g.lx *= LEAST_LENGTH / len;
        g.ly *= LEAST_LENGTH / len;
    }
}

void rl_mouse_give_back(float x, float y)
{
    if (rl_mouse_mode() == RL_MOUSE_MODE_OFF || (x == 0.0f && y == 0.0f))
        return;
    pthread_mutex_lock(&g.lock);
    if (g.captured)
        look_add(x * PER_COUNT, y * PER_COUNT);
    pthread_mutex_unlock(&g.lock);
}

void rl_mouse_set_captured(bool captured)
{
    pthread_mutex_lock(&g.lock);
    if (g.captured != captured)
        g.hid = (rl_input_pointer){ 0 };
    g.captured = captured;
    g.hid_release = false;
    g.lx = g.ly = 0;
    g.dx = g.dy = 0;
    g.next_tick = 0;
    pthread_mutex_unlock(&g.lock);
}

bool rl_mouse_captured(void)
{
    pthread_mutex_lock(&g.lock);
    bool c = g.captured;
    pthread_mutex_unlock(&g.lock);
    return c;
}

/** @brief Whether a program pointed within LIVE_NS of now. Lock held. */
static bool pointing_at(int64_t now) { return g.pointed && now - g.pointed_ns < LIVE_NS; }

/** @brief Whether a program read the wheel within LIVE_NS of now. Lock held. */
static bool wheel_live(int64_t now) { return g.wheel_read && now - g.wheel_ns < LIVE_NS; }

/** @brief Whether the runtime's own pause sheet or text entry has the input now. */
static bool runtime_ui_open(void) { return rl_touchpad_paused() || rl_text_entry_active(); }

void rl_mouse_point(bool over, float x, float y, uint32_t buttons, uint32_t width, uint32_t height)
{
    bool inside = over && x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f;
    pthread_mutex_lock(&g.lock);
    if (g.scripted) {
        if (width && height)
            g.pic_w = width, g.pic_h = height;
        pthread_mutex_unlock(&g.lock);
        return;
    }
    g.over = inside;
    g.px = inside ? x : 0.0f;
    g.py = inside ? y : 0.0f;
    g.held = buttons;
    g.pic_w = width;
    g.pic_h = height;
    pthread_mutex_unlock(&g.lock);
}

void rl_mouse_script_point(float x, float y, uint32_t buttons, uint32_t pressed, float wheel)
{
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    g.scripted = true;
    g.over = x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f;
    g.px = g.over ? x : 0.0f;
    g.py = g.over ? y : 0.0f;
    g.held = buttons;
    if (!g.pic_w || !g.pic_h)
        g.pic_w = 1920, g.pic_h = 1080;
    if (pointing_at(now))
        g.pressed |= pressed;
    if (wheel == wheel && wheel != 0.0f && wheel_live(now))
        g.wheel += wheel;
    pthread_mutex_unlock(&g.lock);
}

void rl_mouse_press(uint32_t button)
{
    if (button >= 32)
        return;
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    if (pointing_at(now) && !g.captured)
        g.pressed |= 1u << button;
    pthread_mutex_unlock(&g.lock);
}

void rl_mouse_wheel(float notches)
{
    if (!(notches == notches) || notches == 0.0f)
        return;
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    if (wheel_live(now)) {
        g.wheel += notches;
        g.wheel = g.wheel > 1e6 ? 1e6 : g.wheel < -1e6 ? -1e6 : g.wheel;
    }
    pthread_mutex_unlock(&g.lock);
}

bool rl_mouse_pointing(void)
{
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    bool p = pointing_at(now);
    pthread_mutex_unlock(&g.lock);
    return p;
}

/** @brief Takes the wheel's whole notches, keeping the fraction, and marks the wheel read. Lock held. */
static int32_t wheel_take(int64_t now)
{
    if (!wheel_live(now))
        g.wheel = 0;
    g.wheel_read = true;
    g.wheel_ns = now;
    double whole = g.wheel < 0 ? ceil(g.wheel) : floor(g.wheel);
    g.wheel -= whole;
    return (int32_t)whole;
}

bool rl_mouse_pointer(float *x, float *y, uint32_t *buttons, uint32_t *pressed, int32_t *wheel)
{
    bool ui = runtime_ui_open();
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    if (!pointing_at(now))
        g.pressed = 0;
    g.pointed = true;
    g.pointed_ns = now;
    int32_t notches = wheel_take(now);
    bool ok = g.over && !g.captured && !ui;
    *x = ok ? g.px : 0.0f;
    *y = ok ? g.py : 0.0f;
    *buttons = ok ? g.held : 0;
    *pressed = ok ? g.pressed : 0;
    *wheel = ok ? notches : 0;
    g.pressed = 0;
    pthread_mutex_unlock(&g.lock);
    return ok;
}

int32_t rl_mouse_wheel_take(void)
{
    bool ui = runtime_ui_open();
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    int32_t notches = wheel_take(now);
    pthread_mutex_unlock(&g.lock);
    return ui ? 0 : notches;
}

bool rl_mouse_picture_size(uint32_t *width, uint32_t *height)
{
    pthread_mutex_lock(&g.lock);
    bool ok = g.pic_w && g.pic_h;
    *width = ok ? g.pic_w : 0;
    *height = ok ? g.pic_h : 0;
    pthread_mutex_unlock(&g.lock);
    return ok;
}

bool relift_pointer(float *x, float *y, uint32_t *buttons, uint32_t *pressed, int32_t *wheel)
{
    return rl_mouse_pointer(x, y, buttons, pressed, wheel);
}

int32_t relift_wheel(void) { return rl_mouse_wheel_take(); }

bool relift_picture_size(uint32_t *width, uint32_t *height) { return rl_mouse_picture_size(width, height); }

bool rl_mouse_hid_requested(uint64_t *generation)
{
    pthread_mutex_lock(&g.lock);
    bool active = g.hid_active;
    if (generation)
        *generation = g.hid_generation;
    pthread_mutex_unlock(&g.lock);
    return active;
}

bool rl_mouse_capture_allowed(void)
{
    pthread_mutex_lock(&g.lock);
    bool active = g.hid_active, release = g.hid_release;
    pthread_mutex_unlock(&g.lock);
    if (release || rl_mouse_pointing())
        return false;
    return active ? rl_setting_bool("input.mouse.capture") : rl_mouse_mode() != RL_MOUSE_MODE_OFF;
}

static bool generic_reader(void)
{
    int mode = rl_mouse_mode();
    if (mode == RL_MOUSE_MODE_STICK)
        return rl_ports_look_bound();
    if (mode != RL_MOUSE_MODE_DELTA)
        return false;
    pthread_mutex_lock(&g.lock);
    bool recent = g.taken && (int64_t)rl_clock_ns() - g.taken_ns < WANT_NS;
    pthread_mutex_unlock(&g.lock);
    return recent;
}

bool rl_mouse_wanted(void)
{
    return rl_setting_bool("input.mouse.capture") && !rl_mouse_pointing() &&
           (rl_mouse_hid_requested(NULL) || generic_reader());
}

static void decay(void)
{
    double len = hypot(g.lx, g.ly);
    if (len > MOST_LENGTH) {
        g.lx *= MOST_LENGTH / len;
        g.ly *= MOST_LENGTH / len;
        len = MOST_LENGTH;
    }
    double c = len < 1.0 ? len : 1.0;
    double keep = 1.0 - c * c * DECAY_RATE;
    double most = 1.0 - LEAST_DECAY;
    keep = keep < most ? (keep > 0 ? keep : 0) : most;
    g.lx *= keep;
    g.ly *= keep;
    if (fabs(g.lx) < 1e-6 && fabs(g.ly) < 1e-6)
        g.lx = g.ly = 0;
}

void rl_mouse_look(int64_t now_ns, float *x, float *y)
{
    *x = *y = 0;
    int mode = rl_mouse_mode();
    pthread_mutex_lock(&g.lock);
    if (mode == RL_MOUSE_MODE_OFF || !g.captured) {
        g.lx = g.ly = 0;
        g.next_tick = 0;
        pthread_mutex_unlock(&g.lock);
        return;
    }
    int64_t ticks = g.next_tick ? (now_ns - g.next_tick) / TICK_NS + 1 : 1;
    if (ticks < 1)
        ticks = 1;
    double len = hypot(g.lx, g.ly);
    double ox = g.lx, oy = g.ly;
    if (len > 1.0) {
        ox /= len;
        oy /= len;
    }
    *x = (float)ox;
    *y = (float)oy;
    for (int64_t i = 0; i < (ticks < MAX_TICKS ? ticks : MAX_TICKS); i++)
        decay();
    g.next_tick = g.next_tick && ticks <= MAX_TICKS ? g.next_tick + ticks * TICK_NS : now_ns + TICK_NS;
    pthread_mutex_unlock(&g.lock);
}

bool rl_mouse_take(int32_t *dx, int32_t *dy)
{
    int mode = rl_mouse_mode();
    int64_t now = (int64_t)rl_clock_ns();
    pthread_mutex_lock(&g.lock);
    if (g.taken && now - g.taken_ns >= LIVE_NS)
        g.dx = g.dy = 0;
    g.taken = true;
    g.taken_ns = now;
    bool ok = mode == RL_MOUSE_MODE_DELTA && g.captured;
    int64_t x = ok ? g.dx : 0, y = ok ? g.dy : 0;
    g.dx = g.dy = 0;
    pthread_mutex_unlock(&g.lock);
    *dx = (int32_t)(x < INT32_MIN ? INT32_MIN : x > INT32_MAX ? INT32_MAX : x);
    *dy = (int32_t)(y < INT32_MIN ? INT32_MIN : y > INT32_MAX ? INT32_MAX : y);
    return ok;
}

bool rl_mouse_take_scaled(float *x, float *y)
{
    int32_t dx, dy;
    bool ok = rl_mouse_take(&dx, &dy);
    double k = rl_mouse_sensitivity();
    double sx = rl_setting_bool("input.mouse.invert_x") ? -1.0 : 1.0;
    double sy = rl_setting_bool("input.mouse.invert_y") ? 1.0 : -1.0;
    *x = (float)(sx * k * dx);
    *y = (float)(sy * k * dy);
    return ok;
}

void rl_mouse_sensitivity_step(int dir)
{
    if (!dir)
        return;
    double s = rl_mouse_sensitivity();
    double n = floor(s * (dir > 0 ? 1.25 : 0.8) * 10.0 + 0.5) / 10.0;
    if (dir > 0 && n <= s)
        n = s + 0.1;
    if (dir < 0 && n >= s)
        n = s - 0.1;
    n = n < 0.1 ? 0.1 : n > 5.0 ? 5.0 : n;
    char text[32];
    snprintf(text, sizeof text, "%.1f", n);
    rl_settings_save("input.mouse.sensitivity", text);
}

/* Lock held: discard published input and invalidate any unpublished host counts. */
static void hid_clear_locked(void)
{
    ++g.hid_generation;
    g.hid = (rl_input_pointer){ 0 };
}

void rl_mouse_hid_request(bool active)
{
    bool keep = !active && rl_setting_bool("input.mouse.capture") && generic_reader();
    pthread_mutex_lock(&g.lock);
    if (g.hid_active != active) {
        hid_clear_locked();
        g.hid_release = !active && g.captured && !keep;
        g.hid_active = active;
    }
    pthread_mutex_unlock(&g.lock);
}

static int32_t add_counts(int32_t a, int32_t b)
{
    int64_t n = (int64_t)a + b;
    return n < INT32_MIN ? INT32_MIN : n > INT32_MAX ? INT32_MAX : (int32_t)n;
}

void rl_mouse_hid_publish(const rl_input_pointer *p, const uint64_t *generation)
{
    pthread_mutex_lock(&g.lock);
    if (g.hid_active && (!generation || *generation == g.hid_generation)) {
        g.hid.dx = add_counts(g.hid.dx, p->dx);
        g.hid.dy = add_counts(g.hid.dy, p->dy);
        g.hid.wheel_x = add_counts(g.hid.wheel_x, p->wheel_x);
        g.hid.wheel = add_counts(g.hid.wheel, p->wheel);
        g.hid.buttons = p->buttons;
        g.hid.x = p->x;
        g.hid.y = p->y;
        g.hid.look_x = p->look_x;
        g.hid.look_y = p->look_y;
    }
    pthread_mutex_unlock(&g.lock);
}

void rl_mouse_hid_clear(void)
{
    pthread_mutex_lock(&g.lock);
    hid_clear_locked();
    pthread_mutex_unlock(&g.lock);
}

bool rl_mouse_hid_current(uint64_t generation)
{
    pthread_mutex_lock(&g.lock);
    bool current = generation == g.hid_generation;
    pthread_mutex_unlock(&g.lock);
    return current;
}

rl_mouse_hid_state rl_mouse_hid_snapshot(rl_input_pointer *pointer, bool from_source, bool consume)
{
    pthread_mutex_lock(&g.lock);
    rl_mouse_hid_state state = { .captured = g.captured, .generation = g.hid_generation };
    if (g.hid_active && !from_source) {
        /* Port bindings and native devices must see the same buttons, even
           after capture loss clears the queue without a host publication. */
        *pointer = g.hid;
        if (consume)
            g.hid.dx = g.hid.dy = g.hid.wheel_x = g.hid.wheel = 0;
    }
    pthread_mutex_unlock(&g.lock);
    return state;
}

void rl_mouse_reset(void)
{
    pthread_mutex_lock(&g.lock);
    g.captured = false;
    g.hid_active = g.hid_release = false;
    hid_clear_locked();
    g.lx = g.ly = 0;
    g.next_tick = 0;
    g.dx = g.dy = 0;
    g.taken = false;
    g.taken_ns = 0;
    g.over = false;
    g.px = g.py = 0;
    g.held = 0;
    g.pic_w = g.pic_h = 0;
    g.pressed = 0;
    g.wheel = 0;
    g.pointed = false;
    g.pointed_ns = 0;
    g.wheel_read = false;
    g.wheel_ns = 0;
    pthread_mutex_unlock(&g.lock);
}
