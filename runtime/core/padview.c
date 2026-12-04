/**
 * @file padview.c
 * @brief Binding text to controls of a controller picture, and the picture's own words for them (padview.h).
 */
#include <relift/padview.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool same(const char *a, size_t n, const char *b) { return strlen(b) == n && !strncmp(a, b, n); }

/** @brief The role a gamepad input name stands for, or -1; *dir is the d-pad direction word, or NULL. */
static int role_of(const char *name, size_t n, const char **dir)
{
    static const struct {
        const char *name;
        int role;
        const char *dir;
    } t[] = {
        { "south", RL_PAD_ROLE_SOUTH, NULL },          { "east", RL_PAD_ROLE_EAST, NULL },
        { "west", RL_PAD_ROLE_WEST, NULL },            { "north", RL_PAD_ROLE_NORTH, NULL },
        { "left_shoulder", RL_PAD_ROLE_L1, NULL },     { "right_shoulder", RL_PAD_ROLE_R1, NULL },
        { "left_trigger", RL_PAD_ROLE_L2, NULL },      { "right_trigger", RL_PAD_ROLE_R2, NULL },
        { "left_stick", RL_PAD_ROLE_LSTICK, NULL },    { "left_x", RL_PAD_ROLE_LSTICK, NULL },
        { "left_y", RL_PAD_ROLE_LSTICK, NULL },        { "right_stick", RL_PAD_ROLE_RSTICK, NULL },
        { "right_x", RL_PAD_ROLE_RSTICK, NULL },       { "right_y", RL_PAD_ROLE_RSTICK, NULL },
        { "start", RL_PAD_ROLE_START, NULL },          { "back", RL_PAD_ROLE_BACK, NULL },
        { "guide", RL_PAD_ROLE_GUIDE, NULL },          { "dpad_up", RL_PAD_ROLE_DPAD, "up" },
        { "dpad_right", RL_PAD_ROLE_DPAD, "right" },   { "dpad_down", RL_PAD_ROLE_DPAD, "down" },
        { "dpad_left", RL_PAD_ROLE_DPAD, "left" },
    };
    *dir = NULL;
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (same(name, n, t[i].name)) {
            *dir = t[i].dir;
            return t[i].role;
        }
    return -1;
}

static bool has(unsigned model, const char *id) { return rl_pad_control_find(model, id) != NULL; }

static void put(rl_padview_target *t, const char *id, const char *anchor)
{
    snprintf(t->id, sizeof t->id, "%s", id);
    snprintf(t->anchor, sizeof t->anchor, "%s", anchor);
}

static const char *key_id(const char *name, size_t n, char *buf, size_t size)
{
    static const struct {
        const char *name, *id;
    } t[] = {
        { "enter", "key-enter" },         { "escape", "key-esc" },          { "left_bracket", "key-lbracket" },
        { "right_bracket", "key-rbracket" }, { "left_ctrl", "key-lctrl" },    { "left_shift", "key-lshift" },
        { "left_alt", "key-lalt" },       { "left_meta", "key-lsuper" },    { "right_ctrl", "key-rctrl" },
        { "right_shift", "key-rshift" },  { "right_alt", "key-ralt" },      { "right_meta", "key-rsuper" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (same(name, n, t[i].name))
            return t[i].id;
    snprintf(buf, size, "key-%.*s", (int)n, name);
    return buf;
}

static bool mouse_id(const char *name, size_t n, char *buf, size_t size)
{
    static const struct {
        const char *name, *id;
    } t[] = { { "left", "mouse-left" }, { "right", "mouse-right" },   { "middle", "mouse-wheel" },
              { "back", "mouse-back" }, { "forward", "mouse-forward" }, { "look_x", "mouse-move" },
              { "look_y", "mouse-move" } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (same(name, n, t[i].name)) {
            snprintf(buf, size, "%s", t[i].id);
            return true;
        }
    return false;
}

static unsigned add(rl_padview_target *out, unsigned n, unsigned max, const char *id, const char *anchor)
{
    for (unsigned i = 0; i < n; i++)
        if (!strcmp(out[i].id, id))
            return n;
    if (n < max)
        put(&out[n++], id, anchor);
    return n;
}

unsigned rl_padview_targets(unsigned model, const char *binding, rl_padview_target *out, unsigned max)
{
    if (!binding || !out || model >= RL_PAD_MODEL_COUNT)
        return 0;
    unsigned n = 0;
    const char *s = binding;
    while (*s && n < max) {
        const char *e = strchr(s, ',');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        const char *colon = memchr(s, ':', len);
        if (colon) {
            size_t dev = (size_t)(colon - s), nl = len - dev - 1;
            const char *name = colon + 1;
            if (nl && (name[nl - 1] == '+' || name[nl - 1] == '-'))
                nl--;
            char id[40];
            if (model == RL_PAD_KBM && same(s, dev, "key")) {
                const char *k = key_id(name, nl, id, sizeof id);
                if (has(model, k))
                    n = add(out, n, max, k, k);
            } else if (model == RL_PAD_KBM && same(s, dev, "mouse")) {
                if (mouse_id(name, nl, id, sizeof id) && has(model, id))
                    n = add(out, n, max, id, id);
            } else if (model != RL_PAD_KBM && dev >= 7 && !strncmp(s, "gamepad", 7)) {
                const char *dir;
                int role = role_of(name, nl, &dir);
                if (same(name, nl, "misc")) {
                    static const char *const extra[] = { "share", "capture", "mute", "qam" };
                    for (unsigned k = 0; k < 4; k++)
                        if (has(model, extra[k])) {
                            n = add(out, n, max, extra[k], extra[k]);
                            break;
                        }
                } else if (role == RL_PAD_ROLE_DPAD) {
                    snprintf(id, sizeof id, "dpad-%s", dir);
                    if (has(model, id))
                        n = add(out, n, max, id, id);
                    else if (rl_pad_role_id(model, role))
                        n = add(out, n, max, rl_pad_role_id(model, role), rl_pad_role_id(model, role));
                } else if (role >= 0 && rl_pad_role_id(model, (unsigned)role)) {
                    const char *c = rl_pad_role_id(model, (unsigned)role);
                    n = add(out, n, max, c, c);
                }
            }
        }
        s = e ? e + 1 : s + len;
    }
    return n;
}

static const char *label_of(const char *id, char *buf, size_t size)
{
    static const struct {
        const char *id, *word;
    } t[] = {
        { "lstick", "Left stick" },  { "rstick", "Right stick" }, { "dpad", "D-pad" },       { "ps", "PS" },
        { "lb", "LB" },              { "rb", "RB" },              { "lt", "LT" },            { "rt", "RT" },
        { "l1", "L1" },              { "r1", "R1" },              { "l2", "L2" },            { "r2", "R2" },
        { "l", "L" },                { "r", "R" },                { "zl", "ZL" },            { "zr", "ZR" },
        { "a", "A" },                { "b", "B" },                { "x", "X" },              { "y", "Y" },
        { "qam", "QAM" },            { "l4", "L4" },              { "l5", "L5" },            { "r4", "R4" },
        { "r5", "R5" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(id, t[i].id))
            return t[i].word;
    snprintf(buf, size, "%s", id);
    if (buf[0] >= 'a' && buf[0] <= 'z')
        buf[0] = (char)(buf[0] - 'a' + 'A');
    return buf;
}

static const char *generic_word(const char *name, size_t n, char *buf, size_t size)
{
    static const struct {
        const char *name, *word;
    } t[] = {
        { "south", "A (south)" },        { "east", "B (east)" },        { "west", "X (west)" },
        { "north", "Y (north)" },        { "left_shoulder", "LB" },     { "right_shoulder", "RB" },
        { "left_trigger", "LT" },        { "right_trigger", "RT" },     { "start", "Start" },
        { "back", "Back" },              { "guide", "Home" },           { "dpad_up", "D-pad up" },
        { "dpad_down", "D-pad down" },   { "dpad_left", "D-pad left" }, { "dpad_right", "D-pad right" },
        { "left_stick", "Left stick press" }, { "right_stick", "Right stick press" }, { "misc", "Extra button" },
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (same(name, n, t[i].name))
            return t[i].word;
    snprintf(buf, size, "%.*s", (int)n, name);
    return buf;
}

void rl_padview_pad_word(unsigned model, const char *token, char *out, size_t size)
{
    if (!out || !size)
        return;
    out[0] = 0;
    if (!token)
        return;
    size_t n = strlen(token);
    char sign = n && (token[n - 1] == '+' || token[n - 1] == '-') ? token[n - 1] : 0;
    if (sign)
        n--;
    char buf[64];
    const char *dir, *word;
    int role = role_of(token, n, &dir);
    if ((same(token, n, "left_x") || same(token, n, "right_x") || same(token, n, "left_y") || same(token, n, "right_y")) &&
        role >= 0 && model < RL_PAD_MODEL_COUNT && rl_pad_role_id(model, (unsigned)role)) {
        bool vertical = token[n - 1] == 'y';
        const char *side = sign == '-' ? (vertical ? " up" : " left") : sign == '+' ? (vertical ? " down" : " right") : "";
        char b2[40];
        snprintf(out, size, "%s%s", label_of(rl_pad_role_id(model, (unsigned)role), b2, sizeof b2), side);
        return;
    }
    if (role >= 0 && role != RL_PAD_ROLE_LSTICK && role != RL_PAD_ROLE_RSTICK && model < RL_PAD_MODEL_COUNT) {
        if (role == RL_PAD_ROLE_DPAD) {
            snprintf(out, size, "D-pad %s", dir);
            return;
        }
        const char *id = rl_pad_role_id(model, (unsigned)role);
        if (id) {
            char b2[40];
            snprintf(out, size, "%s", label_of(id, b2, sizeof b2));
            return;
        }
    }
    if ((same(token, n, "left_stick") || same(token, n, "right_stick")) && model < RL_PAD_MODEL_COUNT && rl_pad_role_id(model, (unsigned)role)) {
        char b2[40];
        snprintf(out, size, "%s press", label_of(rl_pad_role_id(model, (unsigned)role), b2, sizeof b2));
        return;
    }
    word = generic_word(token, n, buf, sizeof buf);
    snprintf(out, size, "%s", word);
}

void rl_padview_mouse_word(const char *name, char *out, size_t size)
{
    static const struct {
        const char *n, *w;
    } m[] = { { "left", "Left click" },   { "right", "Right click" }, { "middle", "Middle click" },
              { "back", "Mouse back" },   { "forward", "Mouse forward" }, { "look_x", "Mouse" },
              { "look_y", "Mouse" } };
    if (!out || !size)
        return;
    for (size_t i = 0; name && i < sizeof m / sizeof m[0]; i++)
        if (!strcmp(name, m[i].n)) {
            snprintf(out, size, "%s", m[i].w);
            return;
        }
    snprintf(out, size, "Mouse %s", name ? name : "");
}

const char *rl_padview_name(unsigned model)
{
    static const char *const names[RL_PAD_MODEL_COUNT] = {
        [RL_PAD_KBM] = "Keyboard and mouse",
        [RL_PAD_XBOX360] = "Xbox 360 pad",
        [RL_PAD_XBOXONE] = "Xbox One pad",
        [RL_PAD_XBOXSERIES] = "Xbox Series pad",
        [RL_PAD_DS4] = "DualShock 4 pad",
        [RL_PAD_DUALSENSE] = "DualSense pad",
        [RL_PAD_SWITCHPRO] = "Pro Controller",
        [RL_PAD_STEAM2015] = "Steam Controller (2015)",
        [RL_PAD_STEAM2026] = "Steam Controller (2026)",
        [RL_PAD_STEAMDECK] = "Steam Deck",
    };
    return model < RL_PAD_MODEL_COUNT && names[model] ? names[model] : "Controller";
}
