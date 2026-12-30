/** Exercise the SI-facing API with an owned pad and a borrowed handle. */
#include <assert.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <relift/ports.h>
#include "ps4host.h"

static int opened = 1, closed;
static OrbisPadData data;
int32_t sceUserServiceInitialize(const void *p) { assert(!p); return 0; }
int32_t sceUserServiceGetInitialUser(int32_t *u) { *u = 5; return 0; }
int32_t scePadInit(void) { return 0; }
int32_t scePadOpen(int32_t u, int32_t type, int32_t index, const void *p)
{
    assert(u == 5 && !type && !index && !p);
    return opened;
}
int32_t scePadGetHandle(int32_t u, int32_t type, int32_t index)
{
    assert(u == 5 && !type && !index);
    return 2;
}
int32_t scePadReadState(int32_t h, OrbisPadData *d)
{
    assert(h == (opened < 0 ? 2 : 1));
    *d = data;
    return 0;
}
int32_t scePadClose(int32_t h) { assert(h == 1); ++closed; return 0; }

int main(void)
{
    const rl_control_decl controls[] = {{"a", RL_CONTROL_BUTTON, "gamepad:south", NULL},
                                        {"stick_y", RL_CONTROL_AXIS, "gamepad:left_y", NULL},
                                        {"l", RL_CONTROL_TRIGGER, "gamepad:left_trigger", NULL}};
    const rl_port_decl port = {"p1", "GameCube", 3, controls};
    assert(rl_ports_declare(&port, 1));
    assert(rl_ports_find("p1", "missing") == RL_PORT_NONE);
    data.connected = true;
    data.buttons = ORBIS_PAD_BUTTON_CROSS;
    data.leftStick.y = 0;
    data.analogButtons.l2 = 128;
    rl_input_snapshot snap, next;
    rl_input_sample(&snap);
    data.connected = false;
    rl_input_sample(&next);
    assert(!next.pads[0].connected);
    assert(rl_ports_eval(rl_ports_find("p1", "a"), &next) == 0);
    assert(rl_ports_eval(rl_ports_find("p1", "a"), &snap) == 1);
    assert(rl_ports_eval(rl_ports_find("p1", "stick_y"), &snap) == 1);
    assert(rl_ports_eval(rl_ports_find("p1", "l"), &snap) == 128 / 255.0f);
    data.connected = true;
    for (int raw = 0; raw <= 255; ++raw) {
        data.leftStick.y = raw;
        rl_input_sample(&next);
        int expected = 128 - raw;
        if (expected > 127)
            expected = 127;
        if (expected > -16 && expected < 16)
            expected = 0;
        assert((int)(127 * rl_ports_eval(rl_ports_find("p1", "stick_y"), &next)) == expected);
    }
    ps4_input_close();
    opened = -1;
    data.connected = true;
    data.leftStick.y = 129;
    rl_input_sample(&next);
    assert(next.pads[0].connected && !next.pads[0].ly);
    ps4_input_close();
    assert(closed == 1);
}
