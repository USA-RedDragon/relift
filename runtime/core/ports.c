/**
 * @file ports.c
 * @brief Declared ports, bindings and control values.
 */
#include <relift/override.h>
#include <relift/ports.h>

#include <relift/frame.h>
#include <relift/input_names.h>
#include <relift/mouse.h>
#include <relift/settings.h>
#include <relift/touchpad.h>

#include "core.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BINDINGS RL_INPUT_BINDING_LIMIT
/** @brief Most inputs one chord joins with '&'. */
#define MAX_PARTS 4

enum { DEV_PAD, DEV_AXIS, DEV_KEY, DEV_MOUSE, DEV_TOUCH, DEV_LOOK };
enum { HALF_FULL, HALF_POS, HALF_NEG };

/** @brief One host input. */
typedef struct part {
    uint8_t dev;
    uint8_t half;
    int8_t pad;
    uint16_t value;
} part;

/**
 * @brief One entry of a binding list: a host input, or a chord of inputs joined by '&' (`gamepad:back&gamepad:start`).
 * A chord reads as its last part while every earlier part is held past half, and 0 otherwise, so it goes down when
 * its last input to go down does, in any order.
 */
typedef struct binding {
    uint8_t dev;
    uint8_t half;
    int8_t pad;
    uint16_t value;
    /** @brief The chord's other parts, in the order written after the first. */
    uint8_t nwith;
    part with[MAX_PARTS - 1];
    /** @brief A press needs the entry held this long (suffix `@1s`, `@1500ms`), 0 for at once. */
    uint16_t hold_ms;
} binding;

typedef struct control {
    char *id;
    uint8_t kind;
    char *defaults;
    char *label;
    binding b[MAX_BINDINGS];
    uint8_t nb;
    int32_t twin;
} control;

typedef struct port {
    char *id;
    char *kind;
    control *c;
    uint32_t n;
    int pad;
} port;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static port *g_ports;
static uint32_t g_nports;

/** @brief Presented frames a hold or a claim lasts without another call. */
#define RENEW_FRAMES 30u
#define MAX_HOLDS 32
#define MAX_CLAIMS 16

/** @brief relift_input_key_tilt's share as float bits (0: none asked) and the frame it was last asked at. */
static uint32_t g_tilt_bits;
static uint64_t g_tilt_frame;

/** @brief A control a program holds at a value in place of its inputs (relift_input_hold). */
typedef struct hold {
    rl_control_ref ref;
    float value;
    uint64_t frame;
} hold;

/** @brief Host inputs a program took for itself (relift_input_claim): they drive no control. */
typedef struct claim {
    char key[96];
    binding b[MAX_BINDINGS];
    uint8_t n;
    uint64_t frame;
} claim;

static hold g_holds[MAX_HOLDS];
static uint32_t g_nholds;
static claim g_claims[MAX_CLAIMS];
static uint32_t g_nclaims;

static const struct {
    const char *kind;
    const char *name;
    unsigned value;
} input_names[] = {
#define X(kind, name, value) { #kind, name, value },
    RL_INPUT_NAMES(X)
#undef X
};

static const char *key_name(unsigned usage)
{
    for (size_t i = 0; i < sizeof input_names / sizeof input_names[0]; i++)
        if (input_names[i].value == usage && !strcmp(input_names[i].kind, "KEY"))
            return input_names[i].name;
    return NULL;
}

static bool key_chord(const binding *b, char *text, size_t size)
{
    if (b->dev != DEV_KEY)
        return false;
    size_t n = 0;
    for (unsigned i = 0; i <= b->nwith; i++) {
        if (i && b->with[i - 1].dev != DEV_KEY)
            return false;
        const char *name = key_name(i ? b->with[i - 1].value : b->value);
        if (!name || strlen(name) + n + 2 >= size)
            return false;
        if (i)
            text[n++] = '+';
        text[n++] = *name >= 'a' && *name <= 'z' ? (char)(*name - 'a' + 'A') : *name;
        while (*++name)
            text[n++] = *name == '_' ? ' ' : *name;
    }
    if (b->half)
        text[n++] = b->half == HALF_NEG ? '-' : '+';
    text[n] = 0;
    if (b->hold_ms)
        snprintf(text + n, size - n, " (%u ms)", b->hold_ms);
    return true;
}

void rl_ports_key_legend(char *out, size_t size)
{
    if (!size)
        return;
    size_t n = 0;
    *out = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nports; i++) {
        const port *p = &g_ports[i];
        for (uint32_t j = 0; j < p->n; j++) {
            const control *c = &p->c[j];
            const char *label = c->label && *c->label ? c->label : c->id;
            bool first = true;
            for (uint8_t k = 0; k < c->nb; k++) {
                char key[192];
                if (!key_chord(&c->b[k], key, sizeof key))
                    continue;
                int len = first ? snprintf(out + n, size - n, "%s%s: %s", n ? " · " : "", label, key)
                                : snprintf(out + n, size - n, ", %s", key);
                if (len < 0 || (size_t)len >= size - n) {
                    out[n] = 0;
                    pthread_mutex_unlock(&g_lock);
                    return;
                }
                n += (size_t)len;
                first = false;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static bool lookup(const char *dev, size_t dlen, const char *name, size_t nlen, part *out)
{
    const char *want = NULL;
    if (dlen >= 7 && !strncmp(dev, "gamepad", 7))
        want = "GAMEPAD";
    else if (dlen == 3 && !strncmp(dev, "key", 3))
        want = "KEY";
    else if (dlen == 5 && !strncmp(dev, "mouse", 5))
        want = "MOUSE";
    else if (dlen == 5 && !strncmp(dev, "touch", 5))
        want = "TOUCH";
    if (!want)
        return false;
    for (size_t i = 0; i < sizeof input_names / sizeof input_names[0]; i++) {
        bool match = strlen(input_names[i].name) == nlen && !strncmp(input_names[i].name, name, nlen);
        if (!match)
            continue;
        if (!strcmp(want, "MOUSE") && !strcmp(input_names[i].kind, "MOUSELOOK")) {
            out->dev = DEV_LOOK;
            out->value = (uint16_t)input_names[i].value;
            return true;
        }
        if (!strcmp(input_names[i].kind, want)) {
            out->dev = !strcmp(want, "GAMEPAD") ? DEV_PAD
                       : !strcmp(want, "KEY")   ? DEV_KEY
                       : !strcmp(want, "TOUCH") ? DEV_TOUCH
                                                : DEV_MOUSE;
            out->value = (uint16_t)input_names[i].value;
            return true;
        }
        if (!strcmp(want, "GAMEPAD") && !strcmp(input_names[i].kind, "AXIS")) {
            out->dev = DEV_AXIS;
            out->value = (uint16_t)input_names[i].value;
            return true;
        }
    }
    return false;
}

static bool parse_part(const char *s, size_t len, part *out)
{
    while (len && *s == ' ') {
        s++;
        len--;
    }
    while (len && s[len - 1] == ' ')
        len--;
    const char *colon = memchr(s, ':', len);
    if (!colon)
        return false;
    size_t dlen = (size_t)(colon - s);
    const char *name = colon + 1;
    size_t nlen = len - dlen - 1;
    memset(out, 0, sizeof *out);
    out->pad = -1;
    if (nlen && name[nlen - 1] == '+') {
        out->half = HALF_POS;
        nlen--;
    } else if (nlen && name[nlen - 1] == '-') {
        out->half = HALF_NEG;
        nlen--;
    }
    if (dlen > 7 && !strncmp(s, "gamepad", 7)) {
        if (dlen != 8 || s[7] < '1' || s[7] > '8')
            return false;
        out->pad = (int8_t)(s[7] - '1');
    }
    return lookup(s, dlen, name, nlen, out);
}

/** @brief Most milliseconds a hold suffix may ask for. */
#define MAX_HOLD_MS 60000u

/** @brief Parses a hold suffix after '@' (`1s`, `1.5s`, `1500ms`) into milliseconds, 1 to MAX_HOLD_MS. */
static bool parse_hold(const char *s, size_t len, uint16_t *ms)
{
    while (len && *s == ' ') {
        s++;
        len--;
    }
    while (len && s[len - 1] == ' ')
        len--;
    uint64_t whole = 0, frac = 0, scale = 1;
    size_t i = 0, digits = 0;
    for (; i < len && s[i] >= '0' && s[i] <= '9' && whole <= MAX_HOLD_MS; i++, digits++)
        whole = whole * 10 + (uint64_t)(s[i] - '0');
    uint64_t v;
    if (len - i == 2 && !strncmp(s + i, "ms", 2)) {
        v = whole;
    } else {
        if (i < len && s[i] == '.') {
            for (i++; i < len && s[i] >= '0' && s[i] <= '9' && scale < 1000; i++, digits++) {
                frac = frac * 10 + (uint64_t)(s[i] - '0');
                scale *= 10;
            }
        }
        if (len - i != 1 || s[i] != 's')
            return false;
        v = whole * 1000 + frac * 1000 / scale;
    }
    if (!digits || !v || v > MAX_HOLD_MS)
        return false;
    *ms = (uint16_t)v;
    return true;
}

/** @brief Parses one list entry: an input, or up to MAX_PARTS inputs joined by '&', then an optional hold `@<time>`. */
static bool parse_one(const char *s, size_t len, binding *out)
{
    part parts[MAX_PARTS];
    uint8_t n = 0;
    uint16_t hold_ms = 0;
    const char *at = memchr(s, '@', len);
    if (at) {
        if (!parse_hold(at + 1, len - (size_t)(at - s) - 1, &hold_ms))
            return false;
        len = (size_t)(at - s);
    }
    for (;;) {
        const char *amp = memchr(s, '&', len);
        size_t plen = amp ? (size_t)(amp - s) : len;
        if (n == MAX_PARTS || !parse_part(s, plen, &parts[n]))
            return false;
        n++;
        if (!amp)
            break;
        len -= plen + 1;
        s = amp + 1;
    }
    memset(out, 0, sizeof *out);
    out->dev = parts[0].dev;
    out->half = parts[0].half;
    out->pad = parts[0].pad;
    out->value = parts[0].value;
    out->nwith = (uint8_t)(n - 1);
    memcpy(out->with, parts + 1, (size_t)(n - 1) * sizeof *parts);
    out->hold_ms = hold_ms;
    return true;
}

/** @brief The first input of b as a part. */
static part head(const binding *b) { return (part){ b->dev, b->half, b->pad, b->value }; }

static bool parse_list(const char *text, binding *b, uint8_t *n)
{
    *n = 0;
    if (!text)
        return true;
    const char *p = text;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) {
            if (*n == MAX_BINDINGS || !parse_one(p, len, &b[*n]))
                return false;
            (*n)++;
        }
        if (!e)
            break;
        p = e + 1;
    }
    return true;
}

static bool remove_matches(char *text, binding button, int pad, bool whole_slot)
{
    int target = button.pad < 0 ? pad : button.pad;
    bool changed = false;
    char *out = text;
    for (const char *p = text; *p;) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        binding b;
        bool remove = false;
        if (parse_one(p, n, &b)) {
            for (uint8_t i = 0; i <= b.nwith && !remove; i++) {
                part input = i ? b.with[i - 1] : head(&b);
                remove = input.dev == button.dev && (whole_slot || input.value == button.value) &&
                         (input.pad < 0 ? pad : input.pad) == target;
            }
        }
        if (remove) {
            changed = true;
        } else if (n) {
            if (out != text)
                *out++ = ',';
            memmove(out, p, n);
            out += n;
        }
        if (!end)
            break;
        p = end + 1;
    }
    *out = 0;
    return changed;
}

bool rl_ports_remove_button(char *text, const char *token, int pad)
{
    binding button;
    return text && token && parse_one(token, strlen(token), &button) && button.dev == DEV_PAD &&
           remove_matches(text, button, pad, false);
}

bool rl_ports_rebind(char *out, size_t size, const char *current, const char *token, int pad)
{
    binding button;
    if (!current || strlen(current) >= size || !parse_one(token, strlen(token), &button))
        return false;
    strcpy(out, current);
    remove_matches(out, button, pad, true);
    size_t used = strlen(out);
    if (used + (used != 0) + strlen(token) >= size)
        return false;
    if (used)
        out[used++] = ',';
    strcpy(out + used, token);
    return rl_ports_valid_binding(out);
}

static int pad_of(const char *id)
{
    if (id[0] == 'p' && id[1] >= '1' && id[1] <= '8' && !id[2])
        return id[1] - '1';
    return 0;
}

static port *find_port(const char *id)
{
    for (uint32_t i = 0; i < g_nports; i++)
        if (!strcmp(g_ports[i].id, id))
            return &g_ports[i];
    return NULL;
}

static bool find_in(const port *p, const char *id, uint32_t *idx)
{
    for (uint32_t i = 0; i < p->n; i++)
        if (!strcmp(p->c[i].id, id)) {
            *idx = i;
            return true;
        }
    return false;
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = malloc(n);
    if (r)
        memcpy(r, s, n);
    return r;
}

static void free_port(port *p)
{
    for (uint32_t i = 0; i < p->n; i++) {
        free(p->c[i].id);
        free(p->c[i].defaults);
        free(p->c[i].label);
    }
    free(p->c);
    free(p->id);
    free(p->kind);
}

static bool validate(const rl_port_decl *d, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        if (!d[i].id || !d[i].kind)
            return false;
        const port *ex = find_port(d[i].id);
        if (ex && strcmp(ex->kind, d[i].kind))
            return false;
        for (uint32_t j = 0; j < d[i].count; j++) {
            const rl_control_decl *c = &d[i].controls[j];
            binding b[MAX_BINDINGS];
            uint8_t n;
            uint32_t at;
            if (!c->id || c->kind > RL_CONTROL_AXIS || !parse_list(c->defaults, b, &n))
                return false;
            if (ex && find_in(ex, c->id, &at))
                return false;
            for (uint32_t k = 0; k < j; k++)
                if (!strcmp(d[i].controls[k].id, c->id))
                    return false;
            for (uint32_t k = 0; k < i; k++)
                if (!strcmp(d[k].id, d[i].id)) {
                    for (uint32_t m = 0; m < d[k].count; m++)
                        if (!strcmp(d[k].controls[m].id, c->id))
                            return false;
                }
        }
    }
    return true;
}

typedef struct setting_slot {
    char key[96];
    rl_setting_def def;
    struct setting_slot *next;
} setting_slot;

static setting_slot *g_slots;

static bool declare_setting(const port *p, control *c)
{
    char key[96];
    if (snprintf(key, sizeof key, "bind.%s.%s", p->id, c->id) >= (int)sizeof key)
        return false;
    setting_slot *t = g_slots;
    while (t && strcmp(t->key, key))
        t = t->next;
    if (!t) {
        t = calloc(1, sizeof *t);
        if (!t)
            return false;
        memcpy(t->key, key, sizeof key);
        t->def.key = t->key;
        t->def.type = RL_SETTING_BINDING;
        t->def.apply = RL_APPLY_LIVE;
        t->def.label = "Binding";
        t->def.page = "Controls";
        t->def.description = "";
        t->next = g_slots;
        g_slots = t;
    }
    char *selected;
    if (!rl_settings_port_default(&t->def, c->defaults, &selected))
        return false;
    bool ok = parse_list(selected, c->b, &c->nb);
    free(selected);
    return ok;
}

static port *first_pad(void)
{
    for (uint32_t i = 0; i < g_nports; i++) {
        const char *id = g_ports[i].id;
        if (!strcmp(id, "p1") || !strcmp(id, "pad") || !strcmp(id, "pad1"))
            return &g_ports[i];
    }
    return NULL;
}

const char *rl_ports_first_pad(void)
{
    pthread_mutex_lock(&g_lock);
    const port *pad = first_pad();
    const char *id = pad ? pad->id : NULL;
    pthread_mutex_unlock(&g_lock);
    return id;
}

/** @brief Merge the touch controls into the first pad only. Lock held. */
static void link_twins(void)
{
    port *p1 = first_pad(), *tp = find_port(RL_TOUCHPAD_PORT);
    for (uint32_t i = 0; p1 && i < p1->n; i++) {
        uint32_t at;
        p1->c[i].twin = tp && find_in(tp, p1->c[i].id, &at) ? (int32_t)at : -1;
    }
}

/** @brief Grows on every change of any control's bindings (rl_ports_binding_serial). */
static uint32_t g_bind_serial;

uint32_t rl_ports_binding_serial(void) { return __atomic_load_n(&g_bind_serial, __ATOMIC_ACQUIRE); }

static void bindings_changed(void) { __atomic_add_fetch(&g_bind_serial, 1, __ATOMIC_RELEASE); }

bool rl_ports_declare(const rl_port_decl *ports, uint32_t count)
{
    bindings_changed();
    pthread_mutex_lock(&g_lock);
    bool ok = validate(ports, count);
    for (uint32_t i = 0; ok && i < count; i++) {
        const rl_port_decl *d = &ports[i];
        port *p = find_port(d->id);
        if (!p) {
            port *np = realloc(g_ports, (g_nports + 1) * sizeof *np);
            if (!np) {
                ok = false;
                break;
            }
            g_ports = np;
            p = &g_ports[g_nports++];
            memset(p, 0, sizeof *p);
            p->id = dup_str(d->id);
            p->kind = dup_str(d->kind);
            p->pad = pad_of(d->id);
        }
        control *nc = realloc(p->c, (p->n + d->count) * sizeof *nc);
        if (!nc && d->count) {
            ok = false;
            break;
        }
        p->c = nc;
        for (uint32_t j = 0; j < d->count; j++) {
            control *c = &p->c[p->n++];
            memset(c, 0, sizeof *c);
            c->id = dup_str(d->controls[j].id);
            c->kind = d->controls[j].kind;
            c->defaults = d->controls[j].defaults ? dup_str(d->controls[j].defaults) : NULL;
            const char *label = d->controls[j].label;
            c->label = label ? dup_str(label) : NULL;
            c->twin = -1;
            if (!c->id || (d->controls[j].defaults && !c->defaults) || (label && !c->label) || !declare_setting(p, c)) {
                free(c->label);
                free(c->id);
                free(c->defaults);
                p->n--;
                ok = false;
                break;
            }
        }
    }
    link_twins();
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void rl_ports_reset(void)
{
    __atomic_store_n(&g_tilt_bits, 0u, __ATOMIC_RELEASE);
    bindings_changed();
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nports; i++)
        free_port(&g_ports[i]);
    free(g_ports);
    g_ports = NULL;
    g_nports = 0;
    g_nholds = 0;
    g_nclaims = 0;
    pthread_mutex_unlock(&g_lock);
}

uint32_t rl_ports_count(void)
{
    pthread_mutex_lock(&g_lock);
    uint32_t n = g_nports;
    pthread_mutex_unlock(&g_lock);
    return n;
}

const char *rl_ports_id(uint32_t index)
{
    pthread_mutex_lock(&g_lock);
    const char *r = index < g_nports ? g_ports[index].id : NULL;
    pthread_mutex_unlock(&g_lock);
    return r;
}

uint32_t rl_ports_control_count(const char *port_id)
{
    pthread_mutex_lock(&g_lock);
    const port *p = find_port(port_id);
    uint32_t n = p ? p->n : 0;
    pthread_mutex_unlock(&g_lock);
    return n;
}

bool rl_ports_control_label(const char *port_id, const char *control_id, char *out, size_t size)
{
    pthread_mutex_lock(&g_lock);
    const port *p = find_port(port_id);
    uint32_t at;
    const char *label = p && find_in(p, control_id, &at) ? p->c[at].label : NULL;
    bool found = label && *label;
    if (found)
        snprintf(out, size, "%s", label);
    pthread_mutex_unlock(&g_lock);
    return found;
}

const char *rl_ports_control_id(const char *port_id, uint32_t index)
{
    pthread_mutex_lock(&g_lock);
    const port *p = find_port(port_id);
    const char *id = p && index < p->n ? p->c[index].id : NULL;
    pthread_mutex_unlock(&g_lock);
    return id;
}

rl_control_ref rl_ports_find(const char *port_id, const char *control_id)
{
    rl_control_ref r = RL_PORT_NONE;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nports; i++) {
        uint32_t c;
        if (!strcmp(g_ports[i].id, port_id) && find_in(&g_ports[i], control_id, &c)) {
            r = (i << 16) | c;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return r;
}

bool rl_ports_bind(const char *port_id, const char *control_id, const char *text)
{
    bool ok = false;
    pthread_mutex_lock(&g_lock);
    port *p = find_port(port_id);
    uint32_t c;
    if (p && find_in(p, control_id, &c)) {
        binding b[MAX_BINDINGS];
        uint8_t n;
        if (parse_list(text, b, &n)) {
            memcpy(p->c[c].b, b, sizeof b);
            p->c[c].nb = n;
            ok = true;
            bindings_changed();
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

void rl_ports_bind_defaults(void)
{
    bindings_changed();
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nports; i++)
        for (uint32_t j = 0; j < g_ports[i].n; j++) {
            control *c = &g_ports[i].c[j];
            parse_list(c->defaults, c->b, &c->nb);
        }
    pthread_mutex_unlock(&g_lock);
}

bool rl_ports_apply_setting(const char *key, const char *value)
{
    if (strncmp(key, "bind.", 5))
        return false;
    const char *dot = strchr(key + 5, '.');
    if (!dot || dot == key + 5 || !dot[1])
        return false;
    char port_id[64];
    size_t n = (size_t)(dot - (key + 5));
    if (n >= sizeof port_id)
        return false;
    memcpy(port_id, key + 5, n);
    port_id[n] = 0;
    return rl_ports_bind(port_id, dot + 1, value);
}

static float one(const part *b, int port_pad, const rl_input_snapshot *s)
{
    float v = 0.0f;
    int pad = b->pad >= 0 ? b->pad : port_pad;
    switch (b->dev) {
    case DEV_PAD:
        if (pad < RL_INPUT_PADS && s->pads[pad].connected && (s->pads[pad].buttons >> b->value & 1u))
            v = 1.0f;
        break;
    case DEV_AXIS: {
        if (pad >= RL_INPUT_PADS || !s->pads[pad].connected)
            break;
        const rl_input_pad *p = &s->pads[pad];
        int16_t raw = b->value == 0 ? p->lx : b->value == 1 ? p->ly : b->value == 2 ? p->rx : p->ry;
        v = (raw < -32767 ? -32767 : raw) / 32767.0f;
        break;
    }
    case DEV_KEY:
        if (b->value < 256 && (s->keys[b->value / 64] >> (b->value % 64) & 1u))
            v = 1.0f;
        break;
    case DEV_TOUCH:
        if (b->value < RL_INPUT_TOUCH_PAD)
            v = s->touch_pad[b->value];
        break;
    case DEV_LOOK:
        v = b->value == 0 ? s->pointer.look_x : s->pointer.look_y;
        v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : v;
        break;
    default:
        if (s->pointer.buttons >> b->value & 1u)
            v = 1.0f;
        break;
    }
    if (b->half == HALF_POS)
        return v > 0.0f ? v : 0.0f;
    if (b->half == HALF_NEG)
        return b->dev == DEV_AXIS ? (v < 0.0f ? v : 0.0f) : -v;
    return v;
}

static bool is_held(float v) { return v > 0.5f || v < -0.5f; }

static part part_at(const binding *b, uint8_t i) { return i ? b->with[i - 1] : head(b); }

/** @brief A chord reads as its last part while all earlier parts are held. */
static bool chord_ready(const binding *b, int pad, const rl_input_snapshot *s)
{
    for (uint8_t i = 0; i < b->nwith; i++) {
        part p = part_at(b, i);
        if (!is_held(one(&p, pad, s)))
            return false;
    }
    return true;
}

static float read_chord(const binding *b, int pad, const rl_input_snapshot *s)
{
    part last = part_at(b, b->nwith);
    return chord_ready(b, pad, s) ? one(&last, pad, s) : 0.0f;
}

void relift_input_key_tilt(float share)
{
    share = share > 1.0f || !(share >= 0.0f) ? 1.0f : share;
    uint32_t bits;
    memcpy(&bits, &share, sizeof bits);
    __atomic_store_n(&g_tilt_frame, rl_frame_count(), __ATOMIC_RELAXED);
    __atomic_store_n(&g_tilt_bits, share == 1.0f ? 0u : bits, __ATOMIC_RELEASE);
}

/** @brief The share keys tilt axes by now (relift_input_key_tilt, while renewed), else 1. */
static float key_tilt(void)
{
    uint32_t bits = __atomic_load_n(&g_tilt_bits, __ATOMIC_ACQUIRE);
    if (!bits || rl_frame_count() - __atomic_load_n(&g_tilt_frame, __ATOMIC_RELAXED) > RENEW_FRAMES)
        return 1.0f;
    float share;
    memcpy(&share, &bits, sizeof share);
    return share;
}

/** @brief The strongest of n bindings for a control of kind; keys on an axis tilt it by tilt (key_tilt). */
static float strongest(const binding *b, uint8_t n, int pad, uint8_t kind, const rl_input_snapshot *s, float tilt)
{
    float best = 0.0f;
    if (kind != RL_CONTROL_AXIS)
        tilt = 1.0f;
    for (uint8_t i = 0; i < n; i++) {
        if (!chord_ready(&b[i], pad, s))
            continue;
        part last = part_at(&b[i], b[i].nwith);
        float v = one(&last, pad, s);
        if (kind == RL_CONTROL_TRIGGER && last.dev == DEV_PAD) {
            int index = last.pad >= 0 ? last.pad : pad;
            if (index >= 0 && index < RL_INPUT_PADS && s->pads[index].connected) {
                const rl_input_pad *p = &s->pads[index];
                uint8_t depth = last.value == RL_BTN_LEFT_TRIGGER ? p->lt : last.value == RL_BTN_RIGHT_TRIGGER ? p->rt : 0;
                if (depth)
                    v = last.half == HALF_NEG ? 0.0f : depth / 255.0f;
            }
        }
        if (last.dev == DEV_KEY)
            v *= tilt;
        if ((v < 0 ? -v : v) > (best < 0 ? -best : best))
            best = v;
    }
    if (kind == RL_CONTROL_BUTTON)
        best = best > 0.5f || best < -0.5f ? 1.0f : 0.0f;
    else if (kind == RL_CONTROL_TRIGGER && best < 0.0f)
        best = 0.0f;
    return best;
}

bool rl_ports_prompt(const char *port_id, const char *control_id, bool keyboard, rl_prompt *out)
{
    return rl_ports_prompt_half(port_id, control_id, keyboard, 0, out);
}

static bool prompt_device(const binding *b, bool keyboard, bool mouse)
{
    if (b->nwith)
        return false;
    if (mouse)
        return b->dev == DEV_MOUSE || b->dev == DEV_LOOK;
    return keyboard ? b->dev == DEV_KEY : (b->dev == DEV_PAD || b->dev == DEV_AXIS);
}

bool rl_ports_prompt_half(const char *port_id, const char *control_id, bool keyboard, int half, rl_prompt *out)
{
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&g_lock);
    port *p = find_port(port_id);
    uint32_t c;
    if (p && find_in(p, control_id, &c)) {
        const control *ct = &p->c[c];
        const uint8_t want = half > 0 ? HALF_POS : half < 0 ? HALF_NEG : 0;
        const binding *pick = NULL;
        for (int mouse = 0; mouse <= (keyboard ? 1 : 0) && !pick; mouse++) {
            for (uint8_t i = 0; i < ct->nb && !pick; i++)
                if (prompt_device(&ct->b[i], keyboard, mouse) && (!want || ct->b[i].half == want))
                    pick = &ct->b[i];
            for (uint8_t i = 0; i < ct->nb && !pick; i++)
                if (prompt_device(&ct->b[i], keyboard, mouse))
                    pick = &ct->b[i];
        }
        if (pick) {
            out->kind = pick->dev == DEV_PAD     ? RL_PROMPT_PAD_BUTTON
                        : pick->dev == DEV_AXIS  ? RL_PROMPT_PAD_AXIS
                        : pick->dev == DEV_KEY   ? RL_PROMPT_KEY
                        : pick->dev == DEV_LOOK  ? RL_PROMPT_MOUSE_LOOK
                                                 : RL_PROMPT_MOUSE;
            out->value = pick->value;
            out->half = pick->half == HALF_POS ? 1 : pick->half == HALF_NEG ? -1 : 0;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return out->kind != RL_PROMPT_NONE;
}

bool rl_ports_look_bound(void)
{
    bool found = false;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nports && !found; i++)
        for (uint32_t j = 0; j < g_ports[i].n && !found; j++) {
            const control *c = &g_ports[i].c[j];
            for (uint8_t k = 0; k < c->nb; k++) {
                found |= c->b[k].dev == DEV_LOOK;
                for (uint8_t m = 0; m < c->b[k].nwith; m++)
                    found |= c->b[k].with[m].dev == DEV_LOOK;
            }
        }
    pthread_mutex_unlock(&g_lock);
    return found;
}

bool rl_ports_valid_binding(const char *text)
{
    binding b[MAX_BINDINGS];
    uint8_t n;
    return text && parse_list(text, b, &n);
}

float rl_ports_read_binding(const char *text, int pad)
{
    binding b[MAX_BINDINGS];
    uint8_t n;
    if (!text || !parse_list(text, b, &n))
        return 0.0f;
    rl_input_snapshot s;
    rl_input_sample(&s);
    return strongest(b, n, pad, RL_CONTROL_AXIS, &s, 1.0f);
}

typedef struct binding_hold {
    uint64_t start;
    bool down, fired;
} binding_hold;

struct rl_binding_state {
    char *text;
    binding_hold hold[MAX_BINDINGS][RL_INPUT_PADS];
};

rl_binding_state *rl_binding_state_new(void) { return calloc(1, sizeof(rl_binding_state)); }

void rl_binding_state_free(rl_binding_state *state)
{
    if (state)
        free(state->text);
    free(state);
}

bool rl_binding_poll(rl_binding_state *state, const char *text, const rl_input_snapshot *prev,
                     const rl_input_snapshot *now, uint64_t now_ns)
{
    binding b[MAX_BINDINGS];
    uint8_t n;
    if (!text || !now || !parse_list(text, b, &n)) {
        if (state)
            memset(state->hold, 0, sizeof state->hold);
        return false;
    }
    if (state && (!state->text || strcmp(state->text, text))) {
        char *copy = dup_str(text);
        free(state->text);
        state->text = copy;
        memset(state->hold, 0, sizeof state->hold);
    }
    bool fired = false;
    for (uint8_t i = 0; i < n; i++) {
        for (int pad = 0; pad < RL_INPUT_PADS; pad++) {
            const bool held = is_held(read_chord(&b[i], pad, now));
            if (!b[i].hold_ms) {
                fired |= held && !(prev && is_held(read_chord(&b[i], pad, prev)));
            } else if (state && state->text) {
                binding_hold *h = &state->hold[i][pad];
                if (!held) {
                    *h = (binding_hold){ 0 };
                } else {
                    if (!h->down || now_ns < h->start)
                        *h = (binding_hold){ .start = now_ns, .down = true };
                    if (!h->fired && now_ns - h->start >= (uint64_t)b[i].hold_ms * 1000000u) {
                        h->fired = true;
                        fired = true;
                    }
                }
            }
        }
    }
    return fired;
}

bool rl_ports_binding_pressed(const char *text, const rl_input_snapshot *prev, const rl_input_snapshot *now)
{
    return rl_binding_poll(NULL, text, prev, now, 0);
}

bool rl_ports_binding_uses(const char *text, const char *token, int pad)
{
    binding b[MAX_BINDINGS];
    uint8_t n;
    part input;
    if (!text || !token || !parse_part(token, strlen(token), &input) || !parse_list(text, b, &n))
        return false;
    for (uint8_t i = 0; i < n; i++)
        for (uint8_t j = 0; j <= b[i].nwith; j++) {
            part key = part_at(&b[i], j);
            if (key.dev == input.dev && key.value == input.value && (key.pad < 0 || key.pad == pad))
                return true;
        }
    return false;
}

/** @brief Whether a hold or claim renewed at frame is still alive now. */
static bool alive(uint64_t frame, uint64_t now) { return now - frame <= RENEW_FRAMES; }

/** @brief Whether b, read for a control of a port on pad, is one of the inputs a live claim took. Lock held. */
static bool claimed(const binding *b, int pad, uint64_t now)
{
    for (uint32_t i = 0; i < g_nclaims; i++) {
        if (!alive(g_claims[i].frame, now))
            continue;
        for (uint8_t k = 0; k < g_claims[i].n; k++) {
            const binding *c = &g_claims[i].b[k];
            for (uint8_t x = 0; x <= c->nwith; x++) {
                part q = part_at(c, x);
                int cp = q.pad >= 0 ? q.pad : 0;
                bool padded = q.dev == DEV_PAD || q.dev == DEV_AXIS;
                for (uint8_t y = 0; y <= b->nwith; y++) {
                    part v = part_at(b, y);
                    int bp = v.pad >= 0 ? v.pad : pad;
                    if (q.dev == v.dev && q.value == v.value && (!padded || cp == bp) &&
                        (q.dev != DEV_AXIS || q.half == HALF_FULL || v.half == HALF_FULL || q.half == v.half))
                        return true;
                }
            }
        }
    }
    return false;
}

/** @brief strongest() over the bindings no live claim took. Lock held. */
static float strongest_free(const binding *b, uint8_t n, int pad, uint8_t kind, const rl_input_snapshot *s,
                            uint64_t now)
{
    if (!g_nclaims)
        return strongest(b, n, pad, kind, s, key_tilt());
    binding f[MAX_BINDINGS];
    uint8_t m = 0;
    for (uint8_t i = 0; i < n; i++)
        if (!claimed(&b[i], pad, now))
            f[m++] = b[i];
    return strongest(f, m, pad, kind, s, key_tilt());
}

float rl_ports_eval(rl_control_ref ref, const rl_input_snapshot *s)
{
    if (ref == RL_PORT_NONE)
        return 0.0f;
    float best = 0.0f;
    uint64_t now = g_nholds || g_nclaims ? rl_frame_count() : 0;
    pthread_mutex_lock(&g_lock);
    uint32_t pi = ref >> 16, ci = ref & 0xffffu;
    if (pi < g_nports && ci < g_ports[pi].n) {
        const port *p = &g_ports[pi];
        const control *c = &p->c[ci];
        best = strongest_free(c->b, c->nb, p->pad, c->kind, s, now);
        port *tp = c->twin >= 0 ? find_port(RL_TOUCHPAD_PORT) : NULL;
        if (tp) {
            const control *t = &tp->c[c->twin];
            float v = strongest_free(t->b, t->nb, tp->pad, c->kind, s, now);
            if ((v < 0 ? -v : v) > (best < 0 ? -best : best))
                best = v;
        }
        for (uint32_t i = 0; i < g_nholds; i++)
            if (g_holds[i].ref == ref && alive(g_holds[i].frame, now))
                best = c->kind == RL_CONTROL_BUTTON ? (g_holds[i].value > 0.5f || g_holds[i].value < -0.5f ? 1.0f : 0.0f)
                       : c->kind == RL_CONTROL_TRIGGER && g_holds[i].value < 0.0f ? 0.0f
                                                                                 : g_holds[i].value;
        float held;
        if (rl_ports_script_value(p->id, c->id, &held))
            best = c->kind == RL_CONTROL_BUTTON ? (held > 0.5f || held < -0.5f ? 1.0f : 0.0f)
                   : c->kind == RL_CONTROL_TRIGGER && held < 0.0f ? 0.0f
                                                                  : held;
    }
    pthread_mutex_unlock(&g_lock);
    return best;
}

float rl_ports_read(rl_control_ref ref)
{
    if (ref == RL_PORT_NONE)
        return 0.0f;
    rl_input_snapshot s;
    rl_input_sample(&s);
    return rl_ports_eval(ref, &s);
}

float relift_input(const char *port_id, const char *control_id)
{
    return rl_ports_read(rl_ports_find(port_id, control_id));
}

void relift_input_hold(const char *port_id, const char *control_id, float value)
{
    rl_control_ref ref = rl_ports_find(port_id, control_id);
    if (ref == RL_PORT_NONE)
        return;
    uint64_t now = rl_frame_count();
    pthread_mutex_lock(&g_lock);
    uint32_t i = 0;
    while (i < g_nholds && g_holds[i].ref != ref)
        i++;
    if (i == g_nholds) {
        for (i = 0; i < g_nholds && alive(g_holds[i].frame, now); i++)
            ;
        if (i == g_nholds && g_nholds < MAX_HOLDS)
            g_nholds++;
    }
    if (i < g_nholds)
        g_holds[i] = (hold){ ref, value, now };
    pthread_mutex_unlock(&g_lock);
}

void relift_input_release(const char *port_id, const char *control_id)
{
    rl_control_ref ref = rl_ports_find(port_id, control_id);
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_nholds; i++)
        if (g_holds[i].ref == ref)
            g_holds[i] = g_holds[--g_nholds];
    pthread_mutex_unlock(&g_lock);
}

void relift_input_claim(const char *key)
{
    const char *text = key ? rl_setting_binding(key) : NULL;
    binding b[MAX_BINDINGS];
    uint8_t n;
    if (!text || strlen(key) >= sizeof g_claims[0].key || !parse_list(text, b, &n))
        return;
    uint64_t now = rl_frame_count();
    pthread_mutex_lock(&g_lock);
    uint32_t i = 0;
    while (i < g_nclaims && strcmp(g_claims[i].key, key))
        i++;
    if (i == g_nclaims) {
        for (i = 0; i < g_nclaims && alive(g_claims[i].frame, now); i++)
            ;
        if (i == g_nclaims && g_nclaims < MAX_CLAIMS)
            g_nclaims++;
    }
    if (i < g_nclaims) {
        claim *c = &g_claims[i];
        strcpy(c->key, key);
        memcpy(c->b, b, sizeof b);
        c->n = n;
        c->frame = now;
    }
    pthread_mutex_unlock(&g_lock);
}

void relift_input_unclaim(const char *key)
{
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; key && i < g_nclaims; i++)
        if (!strcmp(g_claims[i].key, key))
            g_claims[i] = g_claims[--g_nclaims];
    pthread_mutex_unlock(&g_lock);
}

bool relift_mouse_delta(float *x, float *y) { return rl_mouse_take_scaled(x, y); }

void relift_mouse_give_back(float x, float y) { rl_mouse_give_back(x, y); }

bool relift_input_prompt(const char *port, const char *control, rl_prompt *out)
{
    return rl_ports_prompt(port, control, rl_input_family() == RL_FAMILY_KEYBOARD, out);
}

unsigned relift_input_family(void) { return rl_input_family(); }

uint32_t relift_input_family_serial(void) { return rl_input_family_serial(); }