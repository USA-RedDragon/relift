/**
 * @file input_script.c
 * @brief The input script: a debug tool that holds port controls at given
 * guest frames, so that runs without a person at the controls are
 * reproducible. A guest frame is the guest's own clock, not its presents:
 * for a console with a vsync clock, the number of the vsync counted from the
 * start of that clock, so a script reaches the same scene however slowly the host presents. Frames that pass while
 * the blocking shader warm-up screen holds the game back do not count: the script's frame is the guest frame less
 * those, so a step meant for the game is not spent behind the screen, however long the warm-up takes.
 *
 * The script comes from RELIFT_INPUT_SCRIPT or rl_ports_set_script: comma
 * separated steps `<frame>[+<frames>]:<port>.<control>[=<value>]`. A
 * step holds the control at the value (default 1) from guest frame `frame`
 * for `frames` frames (default 6). The guest layer counts frames with
 * rl_ports_script_frame; while a step holds a control, the step's value
 * replaces what the bindings read.
 *
 * A step may be keyed on presents instead: `p<present>` starts it at the guest frame in which present `present` (the
 * count rl_frame_count gives, frames handed to the screen) has been reached, and `+p<presents>` holds it until that
 * many more presents have come, however many guest frames that takes. So a run whose host shows the game at a few
 * presents a second (a capture tool, a slow device) still sees each step for the same game frames: `p300+p120:p1.plus`
 * holds Plus from present 300 for 120 presents, as a long press that skips a cutscene needs. The two forms mix:
 * `9000+p60:p1.a` starts at guest frame 9000 and holds for 60 presents.
 *
 * A step `<frame>:set:<key>=<value>` sets a setting at guest frame `frame`, as a settings screen would while the
 * game runs (a live setting or bundled mod takes it at the next frame boundary).
 *
 * Steps on the port `mouse` drive the pointer a program reads over the picture (rl_mouse_pointer), in place of
 * the host's: `mouse.x` and `mouse.y` (0 to 1 across the picture, from the top left) put it there and it stays;
 * `mouse.left`, `mouse.right`, `mouse.middle`, `mouse.back` and `mouse.forward` hold the button for the step's
 * frames and press it once when the step starts; `mouse.wheel=<-1 to 1>` turns the wheel by that many notches once.
 * So a headless run can click in a game's own menus. Steps on the port `key` hold a host keyboard key (`key.j`,
 * names as in a `key:` binding) for their frames, as if pressed on the host: every binding that reads the key sees it.
 * Steps on the port `menu` drive relift's own menu once when they start, as its keys do: `menu.open` (the pause
 * sheet), `menu.settings` (the settings screen), `menu.close`, `menu.up`, `menu.down`, `menu.left`, `menu.right`,
 * `menu.accept`, `menu.back`, `menu.next` and `menu.prev` (pages), `menu.compact` (the compact bar); `menu.shot`
 * writes the menu's own picture as menu-<frame>.png (RGBA, its alpha kept) into the folder the setting
 * debug.menu_shots names, and the window as shown (the menu over the game) as window-<frame>.png: read back from the
 * window, or in a headless run composed from the game's next frame at the size debug.headless_size names. So a
 * headless run can check the menu.
 *
 * `@<path>` instead of steps follows a file: at each frame the steps
 * appended to it since the last frame are added, separated by commas or
 * newlines, so a driver can steer a running game. A step at the end of the
 * file with no separator after it is added once a frame passes with nothing
 * more appended and it reads as a whole step; until then a writer may still
 * be finishing it. A step whose frame has passed when it is read starts at
 * that frame.
 *
 * Port `host` stands for the player's devices: `<frame>:host.use_<family>`
 * (use_keyboard, use_xbox, use_playstation4, ...) tells relift at that frame
 * that a real device of that family sent input (rl_input_used), so a run
 * shows the prompts following the device last used.
 *
 * RELIFT_SETTINGS_FOLLOW=<path> follows a file of `key=value` lines the same
 * way: each line appended is applied at the next frame (rl_settings_set), so
 * a driver can change a setting, a binding (`bind.<port>.<control>`)
 * included, while the game runs.
 */
#include "core.h"

#include "png.h"
#include "number.h"

#include <relift/frame.h>
#include <relift/menu.h>
#include <relift/mods.h>
#include <relift/mouse.h>
#include <relift/input.h>
#include <relift/input_names.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <relift/warmup.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCRIPT_STEPS_MAX 1024u
#define SCRIPT_HOLD_DEFAULT 6u
#define SCRIPT_ID_MAX 64u
#define SCRIPT_STEP_TEXT_MAX 256u

typedef struct step {
    uint64_t start;
    uint64_t frames;
    /**
     * @brief A step keyed on presents (`p<present>` start, `+p<presents>` hold): the present it starts at and the
     * presents it holds for. Until the present comes the step waits (start PRESENT_WAIT); then its start is the guest
     * frame that present came in, and a hold counted in presents ends at the guest frame its last present passed.
     */
    bool at_present, for_presents;
    uint64_t present, presents;
    /** @brief The step began (its start frame or present came), at present `from`. */
    bool begun;
    uint64_t from;
    float value;
    char port[SCRIPT_ID_MAX];
    char control[SCRIPT_ID_MAX];
    /** @brief A setting step (`<frame>:set:<key>=<value>`): the key, empty for a control step. */
    char key[SCRIPT_ID_MAX];
    /** @brief The setting step's value. */
    char text[SCRIPT_ID_MAX];
    /** @brief The setting step was applied. */
    bool done;
} step;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static step *g_steps;
static uint32_t g_nsteps;
static bool g_loaded;
static uint64_t g_frame;
/** @brief The last guest frame seen and the guest frames that passed behind the blocking warm-up screen. */
static uint64_t g_guest_last, g_held;
static bool g_guest_seen, g_guest_seen_logged;
static FILE *g_follow;
static char g_pending[SCRIPT_STEP_TEXT_MAX];
static size_t g_npending;
static bool g_pending_bad;
static char g_note_line[SCRIPT_STEP_TEXT_MAX * 2];
static size_t g_note_len;
/** @brief A followed file is read only this many frames ahead of the current one, so a long recording streams. */
#define SCRIPT_AHEAD_FRAMES 600u
#define SCRIPT_FOLLOW_STEPS (SCRIPT_STEPS_MAX / 2)
/** @brief Notes of a followed file (`#<frame> <tag> <text>` lines) not handed back yet. */
#define SCRIPT_NOTES_MAX 64u
typedef struct note {
    uint64_t frame;
    char tag[32];
    char text[400];
    bool taken;
} note;
static note g_notes[SCRIPT_NOTES_MAX];
static uint32_t g_nnotes;
/** @brief The script's pointer (`mouse.` steps): whether any started, where it is, buttons held, this frame's presses
 * and wheel notches. */
static bool g_mouse_on;
static float g_mouse_x = 0.5f, g_mouse_y = 0.5f, g_mouse_wheel;
static uint32_t g_mouse_held, g_mouse_pressed;

/** @brief The followed settings file (RELIFT_SETTINGS_FOLLOW), its unfinished line, and whether it was looked for. */
static pthread_mutex_t g_set_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_set_follow;
static char g_set_line[512];
static size_t g_set_n;
static bool g_set_looked;

static bool parse_u64(const char **p, uint64_t *out)
{
    char *end;
    if (**p < '0' || **p > '9')
        return false;
    errno = 0;
    unsigned long long v = strtoull(*p, &end, 10);
    if (errno)
        return false;
    *out = v;
    *p = end;
    return true;
}

static bool parse_id(const char *s, size_t n, char *out)
{
    if (!n || n >= SCRIPT_ID_MAX)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
            return false;
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

/** @brief The start and hold of a present-keyed step before its present comes: never reached, never dropped. */
#define PRESENT_WAIT (UINT64_MAX / 4)

static bool parse_step(const char *s, size_t len, step *out)
{
    char buf[SCRIPT_STEP_TEXT_MAX];
    while (len && (*s == ' ' || *s == '\r')) {
        s++;
        len--;
    }
    while (len && (s[len - 1] == ' ' || s[len - 1] == '\r'))
        len--;
    if (!len || len >= sizeof buf)
        return false;
    memcpy(buf, s, len);
    buf[len] = 0;
    const char *p = buf;
    memset(out, 0, sizeof *out);
    out->frames = SCRIPT_HOLD_DEFAULT;
    out->value = 1.0f;
    if (*p == 'p') {
        p++;
        out->at_present = true;
        if (!parse_u64(&p, &out->present))
            return false;
        out->start = PRESENT_WAIT;
    } else if (!parse_u64(&p, &out->start)) {
        return false;
    }
    if (*p == '+') {
        p++;
        if (*p == 'p') {
            p++;
            out->for_presents = true;
            if (!parse_u64(&p, &out->presents) || out->presents == 0)
                return false;
            out->frames = PRESENT_WAIT;
        } else if (!parse_u64(&p, &out->frames) || out->frames == 0) {
            return false;
        }
    }
    if (*p++ != ':')
        return false;
    if (!strncmp(p, "set:", 4)) {
        const char *k = p + 4, *eq = strchr(k, '=');
        size_t kn = eq ? (size_t)(eq - k) : 0;
        if (!eq || !kn || kn >= sizeof out->key || strlen(eq + 1) >= sizeof out->text)
            return false;
        memcpy(out->key, k, kn);
        out->key[kn] = 0;
        strcpy(out->text, eq + 1);
        out->frames = 1;
        return true;
    }
    const char *dot = strchr(p, '.');
    if (!dot || !parse_id(p, (size_t)(dot - p), out->port))
        return false;
    const char *ctl = dot + 1;
    const char *eq = strchr(ctl, '=');
    if (!parse_id(ctl, eq ? (size_t)(eq - ctl) : strlen(ctl), out->control))
        return false;
    if (eq) {
        char *end;
        double v = strtod(eq + 1, &end);
        if (end == eq + 1 || *end || !(v >= -1.0 && v <= 1.0))
            return false;
        out->value = (float)v;
    }
    return true;
}

static bool parse_script(const char *text, step **out, uint32_t *n)
{
    *out = NULL;
    *n = 0;
    if (!text)
        return true;
    step *steps = NULL;
    uint32_t count = 0;
    const char *p = text;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        bool blank = true;
        for (size_t i = 0; i < len; i++)
            if (p[i] != ' ')
                blank = false;
        if (!blank) {
            step st;
            step *grown = count < SCRIPT_STEPS_MAX && parse_step(p, len, &st)
                              ? realloc(steps, (count + 1) * sizeof *steps)
                              : NULL;
            if (!grown) {
                free(steps);
                return false;
            }
            steps = grown;
            steps[count++] = st;
        }
        if (!e)
            break;
        p = e + 1;
    }
    *out = steps;
    *n = count;
    return true;
}

bool rl_ports_valid_script(const char *text)
{
    step *steps;
    uint32_t n;
    if (!parse_script(text, &steps, &n))
        return false;
    free(steps);
    return true;
}

/** @brief Clears a followed file's end-of-file state so a later read sees bytes appended since; Windows needs the seek too. */
static void resume_read(FILE *f)
{
    clearerr(f);
    fseek(f, 0, SEEK_CUR);
}

static void stop_follow_locked(void)
{
    if (g_follow)
        fclose(g_follow);
    g_follow = NULL;
    g_npending = 0;
    g_pending_bad = false;
    g_note_len = 0;
    g_nnotes = 0;
}

bool rl_ports_follow_script(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        rl_log(RL_LOG_WARN, "input", "input script file %s: %s; ignored", path, strerror(errno));
        return false;
    }
    step *steps = malloc(SCRIPT_FOLLOW_STEPS * sizeof *steps);
    if (!steps) {
        fclose(f);
        rl_log(RL_LOG_WARN, "input", "input script: could not allocate the step buffer for %s", path);
        return false;
    }
    pthread_mutex_lock(&g_lock);
    stop_follow_locked();
    free(g_steps);
    g_steps = steps;
    g_nsteps = 0;
    g_follow = f;
    g_loaded = true;
    g_frame = 0;
    pthread_mutex_unlock(&g_lock);
    rl_log(RL_LOG_INFO, "input", "input script: following %s", path);
    return true;
}

/** @brief A `#<frame> <tag> <text>` note line of a followed file into the notes; other comment lines are skipped. */
static void add_note_locked(const char *s, size_t n)
{
    char buf[SCRIPT_STEP_TEXT_MAX * 2];
    if (n >= sizeof buf)
        n = sizeof buf - 1;
    memcpy(buf, s, n);
    buf[n] = 0;
    char *end = strchr(buf + 1, ' ');
    if (!end || end == buf + 1)
        return;
    *end = 0;
    uint64_t f;
    char error[128];
    if (!rl_number_u64("input script note frame", buf + 1, 10, 0, UINT64_MAX, &f, error, sizeof error)) {
        if (buf[1] >= '0' && buf[1] <= '9')
            rl_log(RL_LOG_WARN, "input", "%s; note ignored", error);
        return;
    }
    char *tag = end + 1, *sp = strchr(tag, ' ');
    if (!sp || sp == tag || (size_t)(sp - tag) >= sizeof g_notes[0].tag)
        return;
    if (g_nnotes == SCRIPT_NOTES_MAX) {
        memmove(g_notes, g_notes + 1, (SCRIPT_NOTES_MAX - 1) * sizeof *g_notes);
        g_nnotes--;
    }
    note *o = &g_notes[g_nnotes++];
    memset(o, 0, sizeof *o);
    o->frame = f;
    memcpy(o->tag, tag, (size_t)(sp - tag));
    snprintf(o->text, sizeof o->text, "%s", sp + 1);
    while (*o->text && (o->text[strlen(o->text) - 1] == '\r' || o->text[strlen(o->text) - 1] == ' '))
        o->text[strlen(o->text) - 1] = 0;
}

static void add_pending_locked(void)
{
    if (g_npending && g_pending[0] == '#')
        return;
    bool blank = true;
    for (size_t i = 0; i < g_npending; i++)
        if (g_pending[i] != ' ' && g_pending[i] != '\r')
            blank = false;
    step st;
    if (blank && !g_pending_bad)
        return;
    if (g_pending_bad || !parse_step(g_pending, g_npending, &st)) {
        rl_log(RL_LOG_WARN, "input", "input script: invalid step; ignored");
        return;
    }
    if (!st.at_present && st.start < g_frame)
        st.start = g_frame;
    g_steps[g_nsteps++] = st;
}

/** @brief Whether the followed file's reading stops for now: enough steps held, or the last read is far ahead. */
static bool far_enough_locked(uint64_t last)
{
    return g_nsteps >= SCRIPT_FOLLOW_STEPS || last > g_frame + SCRIPT_AHEAD_FRAMES;
}

static void read_follow_locked(void)
{
    if (g_nsteps >= SCRIPT_FOLLOW_STEPS)
        return;
    char buf[4096];
    size_t got;
    bool appended = false, stop = false;
    while (!stop && (got = fread(buf, 1, sizeof buf, g_follow)) > 0) {
        appended = true;
        for (size_t i = 0; i < got; i++) {
            if (g_note_len || (!g_npending && buf[i] == '#')) {
                if (buf[i] == '\n') {
                    add_note_locked(g_note_line, g_note_len);
                    g_note_len = 0;
                    if (g_nnotes && far_enough_locked(g_notes[g_nnotes - 1].frame)) {
                        fseek(g_follow, (long)(i + 1) - (long)got, SEEK_CUR);
                        stop = true;
                        break;
                    }
                } else if (g_note_len + 1 < sizeof g_note_line) {
                    g_note_line[g_note_len++] = buf[i];
                }
                continue;
            }
            if (buf[i] == ',' || buf[i] == '\n') {
                uint32_t before = g_nsteps;
                add_pending_locked();
                g_npending = 0;
                g_pending_bad = false;
                if (g_nsteps > before) {
                    const step *last = &g_steps[g_nsteps - 1];
                    /* A pending present counts toward the buffer limit, but not the frame look-ahead limit. */
                    if (!far_enough_locked(last->at_present ? g_frame : last->start))
                        continue;
                    fseek(g_follow, (long)(i + 1) - (long)got, SEEK_CUR);
                    stop = true;
                    break;
                }
            } else if (g_npending + 1 < sizeof g_pending) {
                g_pending[g_npending++] = buf[i];
            } else {
                g_pending_bad = true;
            }
        }
    }
    if (stop)
        return;
    resume_read(g_follow);
    step st;
    if (!appended && g_npending && !g_pending_bad && parse_step(g_pending, g_npending, &st)) {
        add_pending_locked();
        g_npending = 0;
    }
}

/** @brief Resolve the present clock at this script frame; true if the step starts on this tick. Lock held. */
static bool resolve_step_locked(step *st, uint64_t present)
{
    bool starting = !st->begun && (st->at_present ? present >= st->present : g_frame >= st->start);
    if (starting) {
        if (st->at_present)
            st->start = g_frame;
        st->begun = true;
        st->from = present;
    }
    if (st->for_presents && st->begun && st->frames == PRESENT_WAIT && present >= st->from &&
        present - st->from >= st->presents)
        st->frames = g_frame > st->start ? g_frame - st->start : 0;
    return starting;
}

static void drop_done_locked(void)
{
    uint32_t kept = 0;
    for (uint32_t i = 0; i < g_nsteps; i++) {
        const step *st = &g_steps[i];
        /* A host event still fires once when a tick crosses its entire window. */
        if ((!st->begun && !strcmp(st->port, "host")) || st->start + st->frames > g_frame)
            g_steps[kept++] = *st;
    }
    g_nsteps = kept;
}

bool rl_ports_set_script(const char *text)
{
    step *steps;
    uint32_t n;
    if (!parse_script(text, &steps, &n)) {
        rl_log(RL_LOG_WARN, "input", "input script: expected <frame>[+<frames>]:<port>.<control>[=<value>],...; "
                                     "ignored");
        return false;
    }
    pthread_mutex_lock(&g_lock);
    stop_follow_locked();
    free(g_steps);
    g_steps = steps;
    g_nsteps = n;
    g_loaded = true;
    g_frame = 0;
    pthread_mutex_unlock(&g_lock);
    if (n)
        rl_log(RL_LOG_INFO, "input", "input script: %u steps", n);
    return true;
}

static void load_locked(void)
{
    if (g_loaded)
        return;
    g_loaded = true;
    const char *text = getenv("RELIFT_INPUT_SCRIPT");
    if (!text || !*text)
        return;
    pthread_mutex_unlock(&g_lock);
    if (text[0] == '@')
        rl_ports_follow_script(text + 1);
    else
        rl_ports_set_script(text);
    pthread_mutex_lock(&g_lock);
}

/** @brief The bit of a `mouse.` step's button control (enum rl_input_pointer_button), 0 for none. */
static uint32_t mouse_button(const char *control)
{
    static const char *const names[] = { "left", "right", "middle", "back", "forward" };
    for (uint32_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(control, names[i]))
            return 1u << i;
    return 0;
}

/**
 * @brief Folds this frame's `mouse.` steps into the script's pointer: x and y stay where the last step put them,
 * a button step holds the button for its frames and presses it once when it starts, a wheel step turns the wheel
 * by its value in notches once. True once any mouse step has started (the script then owns the pointer). Lock held.
 */
static bool mouse_frame_locked(uint64_t frame)
{
    g_mouse_held = 0;
    for (uint32_t i = 0; i < g_nsteps; i++) {
        step *st = &g_steps[i];
        if (st->key[0] || strcmp(st->port, "mouse") || frame < st->start || frame - st->start >= st->frames)
            continue;
        g_mouse_on = true;
        uint32_t b = mouse_button(st->control);
        bool first = !st->done;
        st->done = true;
        if (!strcmp(st->control, "x")) {
            g_mouse_x = st->value;
        } else if (!strcmp(st->control, "y")) {
            g_mouse_y = st->value;
        } else if (!strcmp(st->control, "wheel")) {
            if (first)
                g_mouse_wheel += st->value;
        } else if (b && st->value > 0.5f) {
            g_mouse_held |= b;
            if (first)
                g_mouse_pressed |= b;
        }
    }
    return g_mouse_on;
}

/** @brief One `menu.` step: drives the menu as its keys do, or writes its picture (menu.shot). */
static void menu_step(const char *control, uint64_t frame)
{
    static const struct {
        const char *name;
        int nav;
    } navs[] = { { "up", RL_MENU_UP },         { "down", RL_MENU_DOWN }, { "left", RL_MENU_LEFT },
                 { "right", RL_MENU_RIGHT },   { "accept", RL_MENU_ACCEPT }, { "back", RL_MENU_BACK },
                 { "next", RL_MENU_NEXT },     { "prev", RL_MENU_PREV },     { "compact", RL_MENU_COMPACT } };
    uint32_t w, h;
    int32_t d[4];
    rl_menu_pixels(&w, &h, d);
    if (!w || !h) {
        unsigned hw = 0, hh = 0;
        const char *size = rl_setting_str("debug.headless_size");
        if (!size || sscanf(size, "%ux%u", &hw, &hh) != 2 || !hw || !hh || hw > 16384 || hh > 16384)
            hw = 1920, hh = 1080;
        rl_menu_view(hw, hh, 0);
    }
    if (!strcmp(control, "open")) {
        rl_menu_open(RL_MENU_PAUSE, false);
    } else if (!strcmp(control, "settings")) {
        rl_menu_open(RL_MENU_SETTINGS, false);
    } else if (!strcmp(control, "close")) {
        rl_menu_resume();
    } else if (!strcmp(control, "shot")) {
        const char *dir = rl_setting_str("debug.menu_shots");
        const uint8_t *px = rl_menu_pixels(&w, &h, d);
        char path[4096];
        if (!dir || !*dir) {
            rl_log(RL_LOG_WARN, "input", "input script: menu.shot needs debug.menu_shots (a folder); no picture");
        } else {
            snprintf(path, sizeof path, "%s/window-%06llu.png", dir, (unsigned long long)frame);
            if (rl_menu_window_shot(path, 2000))
                rl_log(RL_LOG_INFO, "input", "input script: menu.shot %s written", path);
            else if (rl_menu_window_shot_wanted())
                rl_log(RL_LOG_INFO, "input", "input script: menu.shot %s waits for the game's next frame", path);
            else
                rl_log(RL_LOG_WARN, "input", "input script: menu.shot %s could not be read back", path);
        }
        if (dir && *dir && px) {
            snprintf(path, sizeof path, "%s/menu-%06llu.png", dir, (unsigned long long)frame);
            bool ok = rl_png_write_rgba(path, w, h, px, (size_t)w * 4, true);
            rl_log(ok ? RL_LOG_INFO : RL_LOG_WARN, "input", "input script: menu.shot %s %s", path,
                   ok ? "written" : "could not be written");
        }
    } else {
        for (size_t i = 0; i < sizeof navs / sizeof navs[0]; i++)
            if (!strcmp(control, navs[i].name)) {
                rl_menu_nav(navs[i].nav);
                return;
            }
        rl_log(RL_LOG_WARN, "input", "input script: menu.%s is not a menu step; ignored", control);
    }
}

/** @brief A `host.<control>` step: `use_<family>` tells that a device of that family sent input. */
static void host_step_locked(const char *control)
{
    if (strncmp(control, "use_", 4))
        return;
    for (unsigned f = 0; f < RL_FAMILY_COUNT; f++)
        if (!strcmp(control + 4, rl_input_family_name(f))) {
            if (f == RL_FAMILY_KEYBOARD)
                rl_input_used(RL_INPUT_USE_KEY, 0, 0);
            else
                rl_input_used(RL_INPUT_USE_PAD_BUTTON, f, 0);
            return;
        }
    rl_log(RL_LOG_WARN, "input", "input script: host.%s names no family; ignored", control);
}

/**
 * @brief Applies the `key=value` lines appended to RELIFT_SETTINGS_FOLLOW's file since the last frame. Under its own
 * lock, not the script's: a binding setting takes the ports' lock, which reads the script under it.
 */
static void follow_settings(void)
{
    pthread_mutex_lock(&g_set_lock);
    if (!g_set_looked) {
        g_set_looked = true;
        const char *path = getenv("RELIFT_SETTINGS_FOLLOW");
        if (path && *path) {
            g_set_follow = fopen(path, "rb");
            if (g_set_follow)
                rl_log(RL_LOG_INFO, "settings", "settings: following %s", path);
            else
                rl_log(RL_LOG_WARN, "settings", "settings file %s: %s; ignored", path, strerror(errno));
        }
    }
    if (!g_set_follow) {
        pthread_mutex_unlock(&g_set_lock);
        return;
    }
    int c;
    while ((c = fgetc(g_set_follow)) != EOF) {
        if (c != '\n') {
            if (g_set_n + 1 < sizeof g_set_line)
                g_set_line[g_set_n++] = (char)c;
            continue;
        }
        g_set_line[g_set_n] = 0;
        g_set_n = 0;
        char *eq = strchr(g_set_line, '=');
        if (!eq || eq == g_set_line) {
            rl_log(RL_LOG_WARN, "settings", "settings file: expected key=value; ignored");
            continue;
        }
        *eq = 0;
        if (rl_settings_set(g_set_line, eq + 1) == RL_SETTING_OK)
            rl_log(RL_LOG_INFO, "settings", "settings file: %s applied", g_set_line);
    }
    resume_read(g_set_follow);
    pthread_mutex_unlock(&g_set_lock);
}

uint64_t rl_script_frame(void)
{
    pthread_mutex_lock(&g_lock);
    uint64_t f = g_frame;
    pthread_mutex_unlock(&g_lock);
    return f;
}

void rl_ports_script_frame(uint64_t guest)
{
    bool held = rl_warmup_blocking();
    pthread_mutex_lock(&g_lock);
    load_locked();
    if (g_guest_seen && guest > g_guest_last && held)
        g_held += guest - g_guest_last;
    g_guest_seen = true;
    g_guest_last = guest;
    uint64_t frame = guest - g_held;
    bool moved = frame != g_frame || !g_guest_seen_logged;
    g_guest_seen_logged = true;
    g_frame = frame;
    if (g_follow) {
        drop_done_locked();
        read_follow_locked();
    }
    uint64_t present = rl_frame_count();
    step sets[16];
    uint32_t nsets = 0;
    char menus[16][32];
    uint32_t nmenus = 0;
    for (uint32_t i = 0; i < g_nsteps; i++) {
        step *st = &g_steps[i];
        bool starting = resolve_step_locked(st, present);
        if (st->at_present && !st->begun)
            continue;
        if (!st->key[0] && !st->done && !strcmp(st->port, "menu") && st->start <= frame &&
            nmenus < sizeof menus / sizeof menus[0]) {
            st->done = true;
            snprintf(menus[nmenus++], sizeof menus[0], "%s", st->control);
        }
        if (st->key[0]) {
            if (!st->done && st->start <= frame && nsets < sizeof sets / sizeof sets[0]) {
                st->done = true;
                st->frames = frame - st->start + 1;
                sets[nsets++] = *st;
            }
            continue;
        }
        bool host = !strcmp(st->port, "host");
        if ((st->at_present || host) ? starting : (moved && st->start == frame)) {
            rl_log(RL_LOG_INFO, "input", "input script: frame %llu: %s.%s = %g for %llu %s (present %llu)",
                   (unsigned long long)frame, st->port, st->control, (double)st->value,
                   (unsigned long long)(st->for_presents ? st->presents : st->frames),
                   st->for_presents ? "presents" : "frames", (unsigned long long)st->from);
            if (host)
                host_step_locked(st->control);
        }
    }
    bool point = mouse_frame_locked(frame);
    float mx = g_mouse_x, my = g_mouse_y, mwheel = g_mouse_wheel;
    uint32_t mheld = g_mouse_held, mpressed = g_mouse_pressed;
    g_mouse_wheel = 0;
    g_mouse_pressed = 0;
    pthread_mutex_unlock(&g_lock);
    follow_settings();
    if (point)
        rl_mouse_script_point(mx, my, mheld, mpressed, mwheel);
    rl_input_record_frame(frame);
    for (uint32_t i = 0; i < nmenus; i++)
        menu_step(menus[i], frame);
    for (uint32_t i = 0; i < nsets; i++) {
        if (rl_settings_set(sets[i].key, sets[i].text) == RL_SETTING_OK)
            rl_log(RL_LOG_INFO, "input", "input script: frame %llu: setting %s applied", (unsigned long long)frame,
                   sets[i].key);
    }
}

bool rl_ports_script_wanted(void)
{
    pthread_mutex_lock(&g_lock);
    load_locked();
    bool wanted = g_nsteps || g_follow;
    pthread_mutex_unlock(&g_lock);
    return wanted;
}

bool rl_ports_script_value(const char *port, const char *control, float *value)
{
    bool held = false;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nsteps; i++) {
        const step *s = &g_steps[i];
        if (g_frame >= s->start && g_frame - s->start < s->frames && !strcmp(s->port, port) &&
            !strcmp(s->control, control)) {
            *value = s->value;
            held = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return held;
}

/** @brief The USB HID usage of a `key.` step's control, -1 for a name no `key:` binding has. */
static int key_usage(const char *control)
{
    static const struct {
        const char *kind;
        const char *name;
        int value;
    } table[] = {
#define X(kind, name, value) { #kind, name, value },
        RL_INPUT_NAMES(X)
#undef X
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (!strcmp(table[i].kind, "KEY") && !strcmp(table[i].name, control))
            return table[i].value;
    return -1;
}

void rl_ports_script_keys(uint64_t keys[4])
{
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nsteps; i++) {
        const step *s = &g_steps[i];
        if (s->key[0] || strcmp(s->port, "key") || g_frame < s->start || g_frame - s->start >= s->frames ||
            s->value <= 0.5f)
            continue;
        int u = key_usage(s->control);
        if (u >= 0 && u < 256)
            keys[u / 64] |= UINT64_C(1) << (u % 64);
    }
    pthread_mutex_unlock(&g_lock);
}

bool relift_record_expected(const char *tag, char *out, size_t size, uint64_t *frame)
{
    bool found = false;
    pthread_mutex_lock(&g_lock);
    note *best = NULL;
    for (uint32_t i = 0; i < g_nnotes; i++)
        if (g_notes[i].frame <= g_frame && !strcmp(g_notes[i].tag, tag) && (!best || g_notes[i].frame >= best->frame))
            best = &g_notes[i];
    if (best && !best->taken) {
        for (uint32_t i = 0; i < g_nnotes; i++)
            if (!strcmp(g_notes[i].tag, tag) && g_notes[i].frame <= best->frame)
                g_notes[i].taken = true;
        if (size)
            snprintf(out, size, "%s", best->text);
        if (frame)
            *frame = best->frame;
        found = true;
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

bool rl_ports_script_in_use(void)
{
    pthread_mutex_lock(&g_lock);
    load_locked();
    bool used = g_follow || g_nsteps;
    pthread_mutex_unlock(&g_lock);
    return used;
}

void rl_ports_script_reset(void)
{
    pthread_mutex_lock(&g_lock);
    stop_follow_locked();
    free(g_steps);
    g_steps = NULL;
    g_nsteps = 0;
    g_loaded = false;
    g_frame = 0;
    g_guest_last = g_held = 0;
    g_guest_seen = g_guest_seen_logged = false;
    g_mouse_on = false;
    g_mouse_x = g_mouse_y = 0.5f;
    g_mouse_wheel = 0;
    g_mouse_held = g_mouse_pressed = 0;
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_set_lock);
    if (g_set_follow)
        fclose(g_set_follow);
    g_set_follow = NULL;
    g_set_n = 0;
    g_set_looked = false;
    pthread_mutex_unlock(&g_set_lock);
}