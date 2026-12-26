#include "orbis.h"
#include "runner.h"

#include <relift/input.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <string.h>

static uint64_t pad_call(const char *text, uint64_t a0, uint64_t a1)
{
    uint64_t nid;
    if (!rl_orbis_nid_parse(text, &nid))
        return UINT64_MAX;
    const rl_orbis_hle *h = rl_orbis_hle_find(nid);
    if (!h)
        return UINT64_MAX;
    rl_orbis_call k = { .mem = rl_orbis_mem(), .a = { a0, a1 } };
    return h->fn(&k);
}

TEST(orbis_ps5_pad_lifecycle_and_scripted_state_wire)
{
    enum { OUT = 0x400000, BYTES = 120 };
    const char *init = "hv1luiJrqQM", *open = "xk0AcarP3V4", *close = "6ncge5+l5Qs", *read = "YndgXqQVV7c";
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call(open, 1, 0), 0x80920005u);
    CHECK_EQ(pad_call(init, 0, 0), 0);
    CHECK_EQ(pad_call(init, 0, 0), 0);
    CHECK_EQ(pad_call(open, 99, 0), 0x80920001u);
    const uint64_t handle = pad_call(open, 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    CHECK_EQ(pad_call(open, 1, 0), 0x80920004u);
    CHECK_EQ(pad_call(read, handle, 0), 0x80920001u);

    const rl_control_decl cross = { "cross", RL_CONTROL_BUTTON, "gamepad:south" };
    const rl_port_decl port = { "p1", "Test pad", 1, &cross };
    CHECK(rl_ports_declare(&port, 1));
    rl_input_snapshot keyboard = {0};
    keyboard.keys[0] = UINT64_C(1) << 20;
    rl_input_publish(&keyboard);
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    uint8_t keyboard_state[BYTES];
    CHECK(rl_orbis_read(OUT, keyboard_state, sizeof keyboard_state));
    CHECK_EQ(keyboard_state[1] & 0x40, 0);
    CHECK_EQ(rl_settings_set("bind.p1.cross", "key:q"), RL_SETTING_OK);
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    CHECK(rl_orbis_read(OUT, keyboard_state, sizeof keyboard_state));
    CHECK_EQ(keyboard_state[1] & 0x40, 0x40);
    CHECK_EQ(keyboard_state[76], 1);
    CHECK_EQ(keyboard_state[104], 1);
    rl_ports_reset();

    const rl_input_snapshot input = { .pads = {{ .connected = true, .lx = 32767, .ly = 32767, .rx = -32767, .rt = 170,
        .buttons = (1u << RL_BTN_START) | (1u << RL_BTN_RIGHT_TRIGGER) | (1u << RL_BTN_TOUCHPAD) }} };
    rl_input_publish(&input);
    CHECK(rl_ports_set_script("0+1:p1.cross,0+1:p1.l2=0.5"));
    rl_ports_script_frame(0);
    uint8_t state[BYTES + 1];
    memset(state, 0xa5, sizeof state);
    CHECK(rl_orbis_write(OUT, state, sizeof state));
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    CHECK(rl_orbis_read(OUT, state, sizeof state));
    uint64_t stamp;
    memcpy(&stamp, state + 80, sizeof stamp);
    memset(state + 80, 0, sizeof stamp);
    const uint8_t expected[BYTES + 1] = {
        [0] = 8, [1] = 0x43, [2] = 0x10, [4] = 255, [7] = 128, [8] = 128, [9] = 170,
        [26] = 0x80, [27] = 0x3f, [34] = 0x80, [35] = 0x3f, [76] = 1, [104] = 1, [BYTES] = 0xa5,
    };
    CHECK(memcmp(state, expected, sizeof state) == 0);
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    uint64_t again;
    CHECK(rl_orbis_read(OUT + 80, &again, sizeof again));
    CHECK(again >= stamp);
    const char *info = "gjP9-KQzoUk";
    CHECK_EQ(pad_call(info, handle, 0), 0x80920001u);
    uint8_t details[29];
    memset(details, 0xa5, sizeof details);
    CHECK(rl_orbis_write(OUT + 256, details, sizeof details));
    CHECK_EQ(pad_call(info, handle, OUT + 256), 0);
    CHECK(rl_orbis_read(OUT + 256, details, sizeof details));
    uint8_t expected_details[29] = {
        [4] = 0x80, [5] = 0x07, [6] = 0x38, [7] = 0x04, [8] = 13, [9] = 13,
        [11] = 1, [12] = 1, [28] = 0xa5,
    };
    const float density = 44.86f;
    memcpy(expected_details, &density, sizeof density);
    CHECK(memcmp(details, expected_details, sizeof details) == 0);
    CHECK_EQ(pad_call(read, handle, OUT + 0x4000 - 32), 0x80920001u);

    rl_input_publish(&(rl_input_snapshot){0});
    rl_ports_script_frame(1);
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    CHECK(rl_orbis_read(OUT, state, sizeof state));
    memset(state + 80, 0, sizeof stamp);
    const uint8_t virtual_idle[BYTES + 1] = {
        [4] = 128, [5] = 128, [6] = 128, [7] = 128, [26] = 0x80, [27] = 0x3f,
        [34] = 0x80, [35] = 0x3f, [76] = 1, [104] = 1, [BYTES] = 0xa5,
    };
    CHECK(memcmp(state, virtual_idle, sizeof state) == 0);
    CHECK_EQ(pad_call(info, handle, OUT + 256), 0);
    CHECK(rl_orbis_read(OUT + 256, details, sizeof details));
    CHECK(memcmp(details, expected_details, sizeof details) == 0);
    rl_input_publish(&input);
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    CHECK(rl_orbis_read(OUT, state, sizeof state));
    CHECK_EQ(state[76], 1);
    CHECK_EQ(state[104], 1);
    CHECK_EQ(state[8], 0);

    CHECK(rl_ports_set_script("2+1:p1.cross"));
    rl_ports_script_frame(2);
    rl_input_publish(&(rl_input_snapshot){0});
    CHECK_EQ(pad_call(read, handle, OUT), 0);
    CHECK(rl_orbis_read(OUT, state, sizeof state));
    CHECK_EQ(state[1], 0x40);
    CHECK_EQ(state[76], 1);
    CHECK_EQ(state[104], 1);

    CHECK_EQ(pad_call(close, handle, 0), 0);
    CHECK_EQ(pad_call(read, handle, OUT), 0x80920003u);
    CHECK_EQ(pad_call(close, handle, 0), 0x80920003u);
    rl_ports_script_reset();
    rl_ports_reset();
    rl_input_publish(&(rl_input_snapshot){0});
}
