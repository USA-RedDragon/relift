/** @file wii_input.c
 * @brief The Wii Remote and its extension share a player tab with SI.
 */
#include "wii_input.h"
#include <relift/mouse.h>
#include <relift/settings.h>
#include <math.h>
#include <string.h>

static const char *const extensions[] = {"none", "nunchuk", "classic"};
#define EXTENSION(N)                                                                                                   \
    {.key = "wii.p" #N ".extension",                                                                                   \
     .type = RL_SETTING_ENUM,                                                                                          \
     .label = "Wii Remote " #N " extension",                                                                           \
     .description = "Accessory connected to this Wii Remote.",                                                         \
     .apply = RL_APPLY_LIVE,                                                                                           \
     .def_int = 1,                                                                                                     \
     .choices = extensions,                                                                                            \
     .nchoices = 3,                                                                                                    \
     .page = "Controls"}
#define REMOTE(N, ON)                                                                                                  \
    {.key = "wii.p" #N ".remote",                                                                                      \
     .type = RL_SETTING_BOOL,                                                                                          \
     .label = "Wii Remote " #N " connected",                                                                           \
     .description = "Whether this Wii Remote is turned on and asks the console to connect.",                         \
     .apply = RL_APPLY_LIVE,                                                                                           \
     .def_int = ON,                                                                                                    \
     .page = "Controls"}
static const rl_setting_def defs[] = {EXTENSION(1), EXTENSION(2), EXTENSION(3), EXTENSION(4),
                                      REMOTE(1, 1),    REMOTE(2, 0),    REMOTE(3, 0),    REMOTE(4, 0)};
static const char *const ports[] = {"p1", "p2", "p3", "p4"};

enum {
    LEFT,
    RIGHT,
    DOWN,
    UP,
    PLUS,
    TWO,
    ONE,
    B,
    A,
    MINUS,
    HOME,
    C,
    Z,
    LX,
    LY,
    RX,
    RY,
    LT,
    RT,
    SHAKE,
    TILT_X,
    TILT_Y,
    RECENTER,
    CL,
    CR,
    NCONTROLS
};
static const rl_control_decl bindings[NCONTROLS] = {{"wii_left", 0, "gamepad:dpad_left,key:left", "Wii D-pad left"},
                                                    {"wii_right", 0, "gamepad:dpad_right,key:right", "Wii D-pad right"},
                                                    {"wii_down", 0, "gamepad:dpad_down,key:down", "Wii D-pad down"},
                                                    {"wii_up", 0, "gamepad:dpad_up,key:up", "Wii D-pad up"},
                                                    {"wii_plus", 0, "gamepad:start,key:enter", "Wii Plus"},
                                                    {"wii_2", 0, "gamepad:north,key:2", "Wii 2"},
                                                    {"wii_1", 0, "gamepad:west,key:1", "Wii 1"},
                                                    {"wii_b", 0, "gamepad:east,key:z,mouse:right", "Wii B"},
                                                    {"wii_a", 0, "gamepad:south,key:x,mouse:left", "Wii A"},
                                                    {"wii_minus", 0, "gamepad:back,key:minus", "Wii Minus"},
                                                    {"wii_home", 0, "gamepad:left_stick,key:h", "Wii Home"},
                                                    {"wii_c", 0, "gamepad:left_shoulder,key:c", "Wii C"},
                                                    {"wii_z", 0, "gamepad:left_trigger,key:v", "Wii Z"},
                                                    {"wii_stick_x", RL_CONTROL_AXIS, "gamepad:left_x,key:a-,key:d+", "Wii left stick horizontal"},
                                                    {"wii_stick_y", RL_CONTROL_AXIS, "gamepad:left_y,key:s-,key:w+", "Wii left stick vertical"},
                                                    {"wii_right_x", RL_CONTROL_AXIS, "gamepad:right_x", "Wii right stick horizontal"},
                                                    {"wii_right_y", RL_CONTROL_AXIS, "gamepad:right_y", "Wii right stick vertical"},
                                                    {"wii_lt", RL_CONTROL_TRIGGER, "gamepad:left_trigger", "Wii L trigger"},
                                                    {"wii_rt", RL_CONTROL_TRIGGER, "gamepad:right_trigger", "Wii R trigger"},
                                                    {"wii_shake", 0, "gamepad:right_shoulder,key:space", "Wii Shake"},
                                                    {"wii_tilt_x", RL_CONTROL_AXIS, "gamepad:right_x,key:j-,key:l+", "Wii tilt horizontal"},
                                                    {"wii_tilt_y", RL_CONTROL_AXIS, "gamepad:right_y,key:k-,key:i+", "Wii tilt vertical"},
                                                    {"wii_center", 0, "gamepad:right_stick,key:r", "Wii recenter pointer"},
                                                    {"wii_zl", 0, "gamepad:left_shoulder", "Wii ZL"},
                                                    {"wii_zr", 0, "gamepad:right_shoulder", "Wii ZR"}};

void rl_wii_controls_init(rl_wii_controls *c)
{
    rl_settings_declare(defs, sizeof defs / sizeof defs[0]);
    for (unsigned i = 0; i < 4; i++) {
        if (rl_ports_find(ports[i], "wii_a") == RL_PORT_NONE) {
            rl_control_decl controls[NCONTROLS];
            char text[NCONTROLS][64];
            memcpy(controls, bindings, sizeof controls);
            if (i)
                for (unsigned j = 0; j < NCONTROLS; j++) {
                    const char *src = bindings[j].defaults;
                    size_t n = strcspn(src, ",");
                    memcpy(text[j], src, n);
                    text[j][n] = 0;
                    controls[j].defaults = text[j];
                }
            rl_port_decl port = {ports[i], "GameCube", NCONTROLS, controls};
            rl_ports_declare(&port, 1);
        }
        for (unsigned j = 0; j < NCONTROLS; j++)
            c->refs[i][j] = rl_ports_find(ports[i], bindings[j].id);
        c->x[i] = 512;
        c->y[i] = 384;
    }
}
enum rl_wii_extension rl_wii_controls_extension(unsigned player)
{
    return (enum rl_wii_extension)rl_setting_enum(defs[player].key);
}
bool rl_wii_controls_remote(unsigned player) { return player < 4 && rl_setting_bool(defs[4 + player].key); }
static float limit(float x, float max) { return x >= 0 ? (x < max ? x : max) : 0; }
static unsigned stick(float x) { return 128 + (int)(127 * x); }
void rl_wii_controls_sample(rl_wii_controls *c, unsigned i, const rl_input_snapshot *s, uint64_t ms, rl_wii_input *out)
{
    const rl_input_pad *pad = &s->pads[i];
    float v[NCONTROLS];
    for (unsigned j = 0; j < NCONTROLS; j++)
        v[j] = rl_ports_eval(c->refs[i][j], s);
    static const uint16_t core[] = {0x100, 0x200, 0x400, 0x800, 0x1000, 1, 2, 4, 8, 16, 128};
    static const uint16_t classic[NCONTROLS] = {
        2, 0x8000, 0x4000, 1, 0x400, 8, 32, 64, 16, 0x1000, 0x800, [CL] = 128, [CR] = 4, [LT] = 0x2000, [RT] = 0x200};
    *out = (rl_wii_input){.lx = stick(v[LX]),
                          .ly = stick(v[LY]),
                          .rx = stick(v[RX]),
                          .ry = stick(v[RY]),
                          .lt = v[LT] * 255,
                          .rt = v[RT] * 255,
                          .cz = (v[C] > 0.5f) * 2 + (v[Z] > 0.5f)};
    for (unsigned j = 0; j < NCONTROLS; j++)
        if (v[j] > 0.5f) {
            if (j <= HOME)
                out->buttons |= core[j];
            out->classic |= classic[j];
        }
    float g[] = {0, 0, 1};
    if (pad->accel_valid) {
        g[0] = pad->accel[0] / 9.80665f;
        g[1] = -pad->accel[2] / 9.80665f;
        g[2] = pad->accel[1] / 9.80665f;
    }
    g[0] += v[TILT_X];
    g[1] += v[TILT_Y];
    if (v[SHAKE])
        g[2] += ms / 40 % 2 ? 3 : -3;
    for (unsigned k = 0; k < 3; k++)
        out->accel[k] = out->nunchuk[k] = (uint16_t)limit(512 + 104 * g[k], 1023);
    float x, y;
    uint32_t held, pressed;
    int32_t wheel;
    if (!i && rl_mouse_pointer(&x, &y, &held, &pressed, &wheel) &&
        (!pad->gyro_valid || s->pointer.dx || s->pointer.dy || held)) {
        /* The picture is 560 by 420 camera units (Nintendo's DPD convention, wiiuse ir.c's 4:3 box), mirrored in x,
         * its centre 110 units below the camera's centre with the sensor bar above the screen, above it when below. */
        float bar = rl_setting_enum("wii.sensor_bar") ? -110.0f : 110.0f;
        c->x[i] = 512 + (0.5f - x) * 560;
        c->y[i] = 384 + bar + (y - 0.5f) * 420;
        out->visible = true;
    } else if (pad->gyro_valid) {
        float dt = limit((float)(ms - c->last[i]), 50);
        c->x[i] = limit(c->x[i] + dt * pad->gyro[1], 1023);
        c->y[i] = limit(c->y[i] - dt * pad->gyro[0], 767);
        out->visible = true;
    }
    if (v[RECENTER]) {
        c->x[i] = 512;
        c->y[i] = 384;
        out->visible = true;
    }
    c->last[i] = ms;
    out->x = (int)c->x[i];
    out->y = (int)c->y[i];
}
