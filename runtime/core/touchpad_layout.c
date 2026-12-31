/**
 * @file touchpad_layout.c
 * @brief Build both orientations from the first pad, independently of its declaration order.
 */
#include <relift/touchpad_layout.h>
#include <relift/touchpad_controls.h>

#include "touchpad_int.h"

#include <string.h>

enum role {
    TP_A, TP_B, TP_X, TP_Y, TP_C, TP_Z, TP_L, TP_R, TP_ZL, TP_ZR, TP_START, TP_SELECT,
    TP_UP, TP_RIGHT, TP_DOWN, TP_LEFT, TP_SWAP, TP_LAYOUT, TP_LS, TP_RS, TP_CU, TP_CD, TP_CL, TP_CR,
    TP_LX, TP_LY, TP_RX, TP_RY, TP_ROLES
};

typedef struct key {
    const char *id;
    enum role role;
    const char *slot, *legend, *binding;
} key;

#define KEY(id, role, slot, label) { id, TP_##role, slot, label, "touch:" slot },
static const key keys[] = { RL_TOUCHPAD_CONTROLS(KEY) };
#undef KEY

static const key *lookup(const char *id)
{
    for (uint32_t i = 0; id && i < RL_TP_COUNT(keys); i++)
        if (!strcmp(keys[i].id, id))
            return &keys[i];
    return NULL;
}

const char *rl_tp_slot(const char *id)
{
    const key *k = lookup(id);
    return k ? k->slot : id;
}

typedef struct pad_shape {
    const key *k[TP_ROLES];
    rl_control_decl controls[TP_ROLES];
    uint32_t count;
} pad_shape;

static bool classify(pad_shape *shape, const rl_port_decl *pad)
{
    if (!pad || !pad->controls)
        return false;
    const key **k = shape->k;
    for (uint32_t i = 0; i < pad->count; i++) {
        const rl_control_decl *c = &pad->controls[i];
        if (!c->id)
            return false;
        if (!strcmp(c->id, "home") || !strcmp(c->id, "power") || !strcmp(c->id, "reset"))
            continue;
        const key *v = lookup(c->id);
        if (!v || k[v->role] || (v->role >= TP_LX) != (c->kind == RL_CONTROL_AXIS))
            return false;
        k[v->role] = v;
        shape->controls[shape->count++] = (rl_control_decl){ c->id, c->kind, v->binding, c->label };
    }
    if (!k[TP_UP] || !k[TP_RIGHT] || !k[TP_DOWN] || !k[TP_LEFT] || !k[TP_A] || !k[TP_B])
        return false;
    if (!!k[TP_X] != !!k[TP_Y] || !!k[TP_L] != !!k[TP_R] || !!k[TP_SWAP] != !!k[TP_LAYOUT] ||
        !!k[TP_LX] != !!k[TP_LY] || !!k[TP_RX] != !!k[TP_RY])
        return false;
    if (!k[TP_LX])
        return !k[TP_LS] && !k[TP_RS] && !k[TP_RX] && !k[TP_ZL] && !k[TP_ZR] &&
               !k[TP_CU] && !k[TP_CD] && !k[TP_CL] && !k[TP_CR] && !!k[TP_Z] == (k[TP_C] && k[TP_X]);
    if (k[TP_SWAP] || k[TP_C] || (k[TP_RS] && !k[TP_RX]) || ((k[TP_ZL] || k[TP_ZR]) && !k[TP_L]))
        return false;
    if (k[TP_CU] || k[TP_CD] || k[TP_CL] || k[TP_CR])
        return k[TP_CU] && k[TP_CD] && k[TP_CL] && k[TP_CR] && !k[TP_X] && !k[TP_RX] && !k[TP_ZL] && k[TP_L];
    return !k[TP_Z];
}

typedef struct writer {
    rl_touchpad_item *items;
    rl_touchpad_group *groups;
    uint32_t n, ng;
} writer;

static void add(writer *w, rl_touchpad_item item) { w->items[w->n++] = item; }

static void group(writer *w, const char *id, uint32_t count)
{
    w->groups[w->ng++] = (rl_touchpad_group){ id, w->n - count, count };
}

static void pill(writer *w, const key *k, float x, float y, float width, float height)
{
    add(w, (rl_touchpad_item)RL_TP_PILL(k->legend, k->id, x, y, width, height));
}

static void dpad(writer *w, const key *const *k, float x, float y, float size)
{
    add(w, (rl_touchpad_item)RL_TP_DPAD(k[TP_UP]->id, k[TP_RIGHT]->id, k[TP_DOWN]->id, k[TP_LEFT]->id, x, y, size));
    group(w, "dpad", 1);
}

static void face(writer *w, const key *k, float x, float y, float radius)
{
    add(w, (rl_touchpad_item)RL_TP_FACE(k->legend, k->id, x, y, radius));
}

static void diamond(writer *w, const key *const *keys4, float x, float y, float gap, float radius)
{
    face(w, keys4[0], x + gap, y, radius);
    face(w, keys4[1], x, y + gap, radius);
    face(w, keys4[2], x, y - gap, radius);
    face(w, keys4[3], x - gap, y, radius);
}

static void face_buttons(writer *w, const key *const *k, float x, float y, float gap, float radius)
{
    if (k[TP_C]) {
        float base = y + (k[TP_X] ? 25 : 0);
        face(w, k[TP_A], x - 45, base + 22, 23);
        face(w, k[TP_B], x + 2, base - 4, 23);
        face(w, k[TP_C], x + 53, base - 13, 23);
        if (k[TP_X]) {
            face(w, k[TP_X], x - 56, base - 27, 20);
            face(w, k[TP_Y], x - 9, base - 53, 20);
            face(w, k[TP_Z], x + 42, base - 62, 20);
        }
        group(w, "face", k[TP_X] ? 6 : 3);
    } else if (k[TP_X]) {
        diamond(w, k, x, y, gap, radius);
        group(w, "face", 4);
    } else {
        float dx = k[TP_LX] ? gap : 40, dy = k[TP_LX] ? gap / 2 : 24;
        float r = k[TP_LX] ? radius : 32;
        face(w, k[TP_A], x + dx, y - dy, r);
        face(w, k[TP_B], x - dx, y + dy, r);
        group(w, "ab", 2);
    }
}

static void columns(writer *w, const key *const *k, rl_touchpad_layout *layout, bool portrait)
{
    float top = k[TP_L] ? 50 : 0;
    float width = portrait ? 411 : 800, height = portrait ? 220 + top : 336;
    float y = portrait ? 88 + top : 168;
    float mx = width / 2, my = portrait ? y : 36;
    float dx = portrait ? 0 : (k[TP_SWAP] ? 78 : 39), dy = portrait ? (k[TP_SWAP] ? 42 : 21) : 0;
    add(w, (rl_touchpad_item)RL_TP_MENU(mx - dx, my - dy, RL_TP_SMALL_W, RL_TP_SMALL_H));
    if (k[TP_SWAP]) {
        add(w, (rl_touchpad_item)RL_TP_PILL2(k[TP_SWAP]->legend, k[TP_SWAP]->id, k[TP_LAYOUT]->id, mx, my,
                                             RL_TP_SMALL_W, RL_TP_SMALL_H));
        group(w, "swap", 1);
    }
    add(w, (rl_touchpad_item)RL_TP_HIDE(mx + dx, my + dy, RL_TP_SMALL_W, RL_TP_SMALL_H));
    group(w, "hide", 1);
    if (k[TP_L]) {
        pill(w, k[TP_L], 88, 36, RL_TP_COLUMN, RL_TP_SHOULDER_H);
        group(w, k[TP_L]->id, 1);
        pill(w, k[TP_R], width - 88, 36, RL_TP_COLUMN, RL_TP_SHOULDER_H);
        group(w, k[TP_R]->id, 1);
    }
    dpad(w, k, 88, y, RL_TP_COLUMN);
    face_buttons(w, k, width - 88, y, 46, 26);
    if (k[TP_SELECT]) {
        pill(w, k[TP_SELECT], 88, height - 32, RL_TP_SMALL_W, RL_TP_SMALL_H);
        group(w, k[TP_SELECT]->id, 1);
    }
    if (k[TP_START]) {
        pill(w, k[TP_START], width - 88, height - 32, RL_TP_SMALL_W, RL_TP_SMALL_H);
        group(w, k[TP_START]->id, 1);
    }
    *layout = (rl_touchpad_layout){ width, height, w->items, w->n, w->groups, w->ng, true, portrait };
}

static void stick(writer *w, const key *cx, const key *cy, const key *click, const char *id,
                  float x, float y, float radius, float bx, float by)
{
    add(w, (rl_touchpad_item)RL_TP_STICK(cx->id, cy->id, x, y, radius));
    if (click)
        add(w, (rl_touchpad_item)RL_TP_BUTTON(click->legend, click->id, bx, by, 44));
    group(w, id, click ? 2 : 1);
}

static void analog(writer *w, const key *const *k, rl_touchpad_layout *layout, bool p)
{
    float width = p ? 1080 : 2400, height = p ? 2400 : 1080;
    add(w, (rl_touchpad_item)RL_TP_MENU(width / 2, p ? 855 : 50, 230, p ? 78 : 70));
    stick(w, k[TP_LX], k[TP_LY], k[TP_LS], "left_stick", 230, p ? 1440 : 540, p ? 150 : 140,
          p ? 455 : 440, p ? 1350 : 400);
    if (k[TP_RX])
        stick(w, k[TP_RX], k[TP_RY], k[TP_RS], "right_stick", p ? 720 : 1920, p ? 1940 : 900, p ? 150 : 140,
              p ? 950 : 2140, p ? 2000 : 990);
    if (k[TP_CU]) {
        const key *directions[] = { k[TP_CR], k[TP_CD], k[TP_CU], k[TP_CL] };
        diamond(w, directions, p ? 760 : 1920, p ? 1940 : 890, 104, 68);
        group(w, "directions", 4);
    }
    dpad(w, k, p ? 360 : 480, p ? 1940 : 900, p ? 340 : 300);
    face_buttons(w, k, p ? 850 : 2170, p ? 1420 : 540, p ? 120 : 105, p ? 82 : 72);
    for (int side = 0; side < 2; side++) {
        float x = side ? width - 200 : 200, y = p ? 960 : 100;
        const key *trigger = side ? k[TP_ZR] : k[TP_ZL] ? k[TP_ZL] : k[TP_Z];
        const key *shoulder = side ? k[TP_R] : k[TP_L];
        if (trigger)
            pill(w, trigger, x, y, p ? 320 : 300, p ? 96 : 92);
        if (shoulder) {
            pill(w, shoulder, x, y + 115, p ? 320 : 300, p ? 96 : 92);
            group(w, side ? "right_shoulder" : "left_shoulder", trigger ? 2 : 1);
        }
    }
    for (int side = 0; side < 2; side++) {
        const key *center = side ? k[TP_START] : k[TP_SELECT];
        if (center) {
            float x = p ? 455 : 500;
            pill(w, center, side ? width - x : x, p ? 1025 : 80, p ? 170 : 150, p ? 70 : 64);
            group(w, center->id, 1);
        }
    }
    add(w, (rl_touchpad_item)RL_TP_HIDE(p ? 960 : 120, p ? 2200 : 1026, 130, 56));
    group(w, "hide", 1);
    *layout = (rl_touchpad_layout){ width, height, w->items, w->n, w->groups, w->ng, false, false };
}

static const rl_touchpad_guest *build(rl_touchpad_defaults *out, const pad_shape *shape, const char *name,
                                      uint32_t width, uint32_t height, const rl_touchpad_hint *hint)
{
    rl_touchpad_guest *guest = &out->guest;
    *guest = (rl_touchpad_guest){ .name = name, .picture_width = width, .picture_height = height,
                                 .integer_scale = !hint || !hint->fractional, .game_touch = hint && hint->game_touch,
                                 .keep_clear = hint && hint->keep_clear };
    for (int i = 0; i < 2; i++) {
        writer w = { .items = out->items[i], .groups = out->groups[i] };
        rl_touchpad_layout *layout = i ? &guest->landscape : &guest->portrait;
        if (shape->k[TP_LX])
            analog(&w, shape->k, layout, !i);
        else
            columns(&w, shape->k, layout, !i);
    }
    return guest;
}

const rl_touchpad_guest *rl_touchpad_build(rl_touchpad_defaults *out, const rl_port_decl *pad, const char *name,
                                            uint32_t width, uint32_t height, const rl_touchpad_hint *hint)
{
    pad_shape shape = { 0 };
    if (!out || !name || !width || !height || !classify(&shape, pad))
        return NULL;
    return build(out, &shape, name, width, height, hint);
}

bool rl_touchpad_attach(const rl_port_decl *pad, const char *name, uint32_t width, uint32_t height,
                        const rl_touchpad_hint *hint)
{
    static rl_touchpad_defaults defaults;
    pad_shape shape = { 0 };
    const char *first = rl_ports_first_pad();
    if (!first || !pad || !pad->id || strcmp(first, pad->id) || rl_touchpad_current() || !name || !width || !height ||
        !classify(&shape, pad))
        return false;
    for (uint32_t i = 0; i < shape.count; i++)
        if (rl_ports_find(first, shape.controls[i].id) == RL_PORT_NONE)
            return false;
    rl_port_decl mirror = { RL_TOUCHPAD_PORT, "On-screen controller", shape.count, shape.controls };
    if (!rl_ports_declare(&mirror, 1))
        return false;
    rl_touchpad_declare(build(&defaults, &shape, name, width, height, hint));
    return true;
}
