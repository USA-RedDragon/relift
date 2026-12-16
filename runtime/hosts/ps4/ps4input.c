/** @file ps4input.c
 *  @brief One DualShock on the initial user, with the fixed GameCube SI bindings.
 */
#include "ps4host.h"
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <relift/pad_audio.h>
#include <relift/ports.h>
#include <string.h>

static int handle = -1;
static bool owned, tried;

static void open_pad(void)
{
    tried = true;
    int32_t user;
    sceUserServiceInitialize(NULL);
    if (sceUserServiceGetInitialUser(&user) < 0)
        return;
    scePadInit();
    handle = scePadOpen(user, 0, 0, NULL);
    owned = handle >= 0;
    if (!owned)
        handle = scePadGetHandle(user, 0, 0);
}

void ps4_input_close(void)
{
    if (owned)
        scePadClose(handle);
    handle = -1;
    owned = tried = false;
}

static int16_t axis(uint8_t value)
{
    int v = (int)value - 128;
    if (v > -16 && v < 16)
        return 0;
    /* SI truncates 127 * axis. Round away from zero here so the two conversions
     * preserve every step outside the dead zone. */
    if (v < -127)
        return -32767;
    return (v * 32767 + (v < 0 ? -126 : 126)) / 127;
}

void rl_input_sample(rl_input_snapshot *out)
{
    memset(out, 0, sizeof *out);
    if (!tried)
        open_pad();
    OrbisPadData d = {0};
    if (handle < 0 || scePadReadState(handle, &d) < 0 || !d.connected)
        return;
    rl_input_pad *p = &out->pads[0];
    p->connected = true;
    p->family = RL_FAMILY_PLAYSTATION4;
    p->lx = axis(d.leftStick.x);
    p->ly = -axis(d.leftStick.y);
    p->rx = axis(d.rightStick.x);
    p->ry = -axis(d.rightStick.y);
    p->lt = d.analogButtons.l2;
    p->rt = d.analogButtons.r2;
    static const uint32_t masks[] = {
        [RL_BTN_SOUTH] = ORBIS_PAD_BUTTON_CROSS, [RL_BTN_WEST] = ORBIS_PAD_BUTTON_SQUARE,
        [RL_BTN_EAST] = ORBIS_PAD_BUTTON_CIRCLE, [RL_BTN_NORTH] = ORBIS_PAD_BUTTON_TRIANGLE,
        [RL_BTN_START] = ORBIS_PAD_BUTTON_OPTIONS, [RL_BTN_RIGHT_SHOULDER] = ORBIS_PAD_BUTTON_R1,
        [RL_BTN_DPAD_UP] = ORBIS_PAD_BUTTON_UP, [RL_BTN_DPAD_DOWN] = ORBIS_PAD_BUTTON_DOWN,
        [RL_BTN_DPAD_LEFT] = ORBIS_PAD_BUTTON_LEFT, [RL_BTN_DPAD_RIGHT] = ORBIS_PAD_BUTTON_RIGHT,
    };
    for (unsigned i = 0; i < sizeof masks / sizeof *masks; i++)
        if (d.buttons & masks[i])
            p->buttons |= 1u << i;
}

enum { LX = 32, LY, RX, RY, LT, RT };
static const struct { const char *id; unsigned binding; } controls[] = {
    {"left", RL_BTN_DPAD_LEFT}, {"right", RL_BTN_DPAD_RIGHT}, {"down", RL_BTN_DPAD_DOWN}, {"up", RL_BTN_DPAD_UP},
    {"a", RL_BTN_SOUTH}, {"b", RL_BTN_WEST}, {"x", RL_BTN_EAST}, {"y", RL_BTN_NORTH},
    {"z", RL_BTN_RIGHT_SHOULDER}, {"start", RL_BTN_START}, {"l", LT}, {"r", RT},
    {"stick_x", LX}, {"stick_y", LY}, {"c_x", RX}, {"c_y", RY},
};

static unsigned declared[4];
static int player(const char *port)
{
    return port[0] == 'p' && port[1] >= '1' && port[1] <= '4' && !port[2] ? port[1] - '1' : -1;
}

static unsigned control_index(const char *id)
{
    for (unsigned i = 0; i < sizeof controls / sizeof *controls; i++)
        if (!strcmp(id, controls[i].id))
            return i;
    return RL_PORT_NONE;
}

bool rl_ports_declare(const rl_port_decl *ports, uint32_t count)
{
    unsigned pending[4];
    memcpy(pending, declared, sizeof pending);
    for (uint32_t i = 0; i < count; ++i) {
        int p = player(ports[i].id);
        if (p < 0 || strcmp(ports[i].kind, "GameCube"))
            return false;
        for (unsigned j = 0; j < ports[i].count; ++j) {
            unsigned k = control_index(ports[i].controls[j].id);
            if (k == RL_PORT_NONE || (pending[p] & (1u << k)))
                return false;
            pending[p] |= 1u << k;
        }
    }
    memcpy(declared, pending, sizeof declared);
    return true;
}

rl_control_ref rl_ports_find(const char *port, const char *control)
{
    int p = player(port);
    unsigned k = control_index(control);
    if (p < 0 || k == RL_PORT_NONE || !(declared[p] & (1u << k)))
        return RL_PORT_NONE;
    return (unsigned)p << 16 | k;
}

float rl_ports_eval(rl_control_ref ref, const rl_input_snapshot *s)
{
    unsigned i = ref >> 16, k = ref & 0xffff;
    if (i >= 4 || k >= sizeof controls / sizeof *controls || !s->pads[i].connected)
        return 0;
    const rl_input_pad *p = &s->pads[i];
    switch (controls[k].binding) {
    case LX: return p->lx / 32767.0f;
    case LY: return p->ly / 32767.0f;
    case RX: return p->rx / 32767.0f;
    case RY: return p->ry / 32767.0f;
    case LT: return p->lt / 255.0f;
    case RT: return p->rt / 255.0f;
    default: return (p->buttons >> controls[k].binding) & 1u;
    }
}

void rl_ports_script_frame(uint64_t frame) { (void)frame; }
void rl_pad_haptics(uint32_t player, uint32_t side, const rl_haptic *h)
{
    (void)player;
    (void)side;
    (void)h;
}
