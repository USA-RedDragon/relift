#include "orbis.h"
#include "runner.h"

#include <relift/input.h>
#include <relift/menu.h>
#include <relift/pad_audio.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <setjmp.h>
#include <stdlib.h>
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

static uint8_t sent[47];
static size_t sent_bytes;
static uint32_t sent_player;
static rl_pad_output_kind sent_kind;

static rl_pad_output_result accept_feedback(uint32_t player, rl_pad_output_kind kind, const uint8_t *value, size_t bytes)
{
    sent_player = player;
    sent_kind = kind;
    memset(sent, 0, sizeof sent);
    sent_bytes = bytes;
    if (bytes <= sizeof sent)
        memcpy(sent, value, bytes);
    if (kind == RL_PAD_OUTPUT_LED && value[0] == 1)
        return RL_PAD_OUTPUT_UNSUPPORTED;
    if (kind == RL_PAD_OUTPUT_RUMBLE && value[0] == 2)
        return RL_PAD_OUTPUT_FAILED;
    return RL_PAD_OUTPUT_ACCEPTED;
}

TEST(orbis_ps5_pad_lookup_lifetime)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const char *lookup = "u1GRHp+oWoY";
    CHECK_EQ(pad_call(lookup, 1, 0), 0x80920008u);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    CHECK_EQ(pad_call(lookup, 1, 0), 0x80920008u);
    uint64_t first = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(first && first <= INT32_MAX);
    CHECK_EQ(pad_call(lookup, 1, 0), first);
    CHECK_EQ(pad_call(lookup, 2, 0), 0x80920008u);
    CHECK_EQ(pad_call(lookup, 1, 1), 0x80920008u);
    CHECK_EQ(pad_call(lookup, 1, 0), first);
    CHECK_EQ(pad_call("6ncge5+l5Qs", first, 0), 0);
    CHECK_EQ(pad_call(lookup, 1, 0), 0x80920008u);
    uint64_t next = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(next && next <= INT32_MAX && first != next);
    CHECK_EQ(pad_call(lookup, 1, 0), next);
    CHECK_EQ(pad_call("6ncge5+l5Qs", next, 0), 0);
}

TEST(orbis_ps5_pad_both_disabled)
{
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t h = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(h && h <= INT32_MAX);
    uint8_t off[120] = {3}, state[66];
    memset(state, 0xcc, sizeof state);
    CHECK(rl_orbis_write(OUT, state, sizeof state));
    CHECK(rl_orbis_write(OUT + 128, off, sizeof off));
    const char *query = "znaWI0gpuo8";
    CHECK_EQ(pad_call(query, h, OUT + 1), 0x80920101u);
    CHECK_EQ(pad_call("2JgFB2n9oUM", h, OUT + 128), 0);
    CHECK_EQ(pad_call(query, h, OUT + 1), 0x80920101u);
    static const rl_pad_hw actuator = { .output = accept_feedback };
    rl_pad_hw_set(&actuator);
    CHECK_EQ(pad_call("2JgFB2n9oUM", h, OUT + 128), 0);
    CHECK_EQ(sent[0], 12);
    CHECK_EQ(sent[10], 5);
    CHECK_EQ(sent[21], 5);
    CHECK_EQ(pad_call(query, h + 1, OUT + 1), 0x80920003u);
    CHECK_EQ(pad_call(query, h, 0), 0x80920001u);
    CHECK_EQ(pad_call(query, h, OUT + 0x3ff9), 0x80920001u);
    CHECK_EQ(pad_call(query, h, OUT + 1), 0);
    CHECK(rl_orbis_read(OUT, state, sizeof state));
    for (unsigned i = 0; i < sizeof state; ++i)
        CHECK_EQ(state[i], i && i <= 8 ? 0 : 0xcc);
    off[0] = 1;
    off[8] = 1;
    off[17] = 4;
    CHECK(rl_orbis_write(OUT + 128, off, sizeof off));
    CHECK_EQ(pad_call("2JgFB2n9oUM", h, OUT + 128), 0);
    CHECK_EQ(pad_call(query, h, OUT + 1), 0x80920101u);
    CHECK(rl_orbis_write(OUT + 128, (uint8_t[120]){3}, sizeof off));
    CHECK_EQ(pad_call("2JgFB2n9oUM", h, OUT + 128), 0);
    CHECK_EQ(pad_call(query, h, OUT + 1), 0);
    CHECK_EQ(pad_call("6ncge5+l5Qs", h, 0), 0);
    CHECK_EQ(pad_call(query, h, OUT + 1), 0x80920003u);
    const uint64_t reopened = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(reopened && reopened <= INT32_MAX && reopened != h);
    CHECK_EQ(pad_call(query, reopened, OUT + 1), 0x80920101u);
    CHECK_EQ(pad_call("6ncge5+l5Qs", reopened, 0), 0);
    rl_pad_hw_set(NULL);
}

TEST(orbis_ps5_pad_reopen_and_input_boundaries)
{
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t first = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(first && first <= INT32_MAX);
    CHECK_EQ(pad_call("6ncge5+l5Qs", first, 0), 0);
    const uint64_t next = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(next && next <= INT32_MAX && next != first);
    CHECK_EQ(pad_call("YndgXqQVV7c", first, OUT), 0x80920003u);
    CHECK_EQ(pad_call("6ncge5+l5Qs", first, 0), 0x80920003u);
    for (unsigned i = 0; i <= 255; ++i) {
        const rl_input_snapshot sample = { .pads = {{ .connected = true, .lx = -32767, .ly = -32767,
            .rx = 32767, .ry = 32767, .lt = (uint8_t)i, .rt = (uint8_t)(255 - i) }} };
        rl_input_publish(&sample);
        const uint64_t before = rl_guest_clock_ns() / 1000;
        CHECK_EQ(pad_call("YndgXqQVV7c", next, OUT), 0);
        const uint64_t after = rl_guest_clock_ns() / 1000;
        uint8_t state[120];
        CHECK(rl_orbis_read(OUT, state, sizeof state));
        uint64_t stamp;
        memcpy(&stamp, state + 80, sizeof stamp);
        CHECK(stamp >= before && stamp <= after);
        CHECK_EQ(state[1], i >= 128 ? 1 : 2);
        CHECK_EQ(state[4], 0);
        CHECK_EQ(state[5], 255);
        CHECK_EQ(state[6], 255);
        CHECK_EQ(state[7], 0);
        CHECK_EQ(state[8], i);
        CHECK_EQ(state[9], 255 - i);
        CHECK_EQ(state[76], 1);
        CHECK_EQ(state[104], 1);
    }
    CHECK_EQ(pad_call("6ncge5+l5Qs", next, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

TEST(orbis_ps5_pad_controls_page_rebinds_cross)
{
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    T_SCOPED_DIR(home);
    CHECK(t_scoped_dir_make(&home, "orbis-pad-XXXXXX"));
    CHECK_EQ(setenv("HOME", home.path, 1), 0);
    CHECK_EQ(setenv("XDG_DATA_HOME", home.path, 1), 0);
    rl_settings_test_all_layer(1);
    rl_settings_set_app("orbis-pad-test");
    static const rl_control_decl face[] = {
        { "cross", RL_CONTROL_BUTTON, "gamepad:south,key:k", NULL },
        { "circle", RL_CONTROL_BUTTON, "gamepad:east,key:l", NULL },
    };
    static const rl_port_decl pad = { "p1", "DualSense", 2, face };
    CHECK(rl_ports_declare(&pad, 1));
    char *args[] = { "orbis-pad-test", NULL };
    rl_settings_args(1, args);
    rl_input_snapshot input = { .pads = {{ .connected = true, .buttons = 1u << RL_BTN_EAST }} };
    rl_input_publish(&input);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK_EQ(rl_orbis_ld64(OUT) & 0x6000, 0x2000);
    rl_menu_view(1920, 1080, 0);
    rl_menu_open(RL_MENU_SETTINGS, false);
    CHECK(rl_menu_show_page("Controls"));
    char title[128], rows[64][128];
    const int count = (int)rl_menu_test_rows(title, sizeof title, rows, 64);
    int row = 0;
    while (row < count && strcmp(rows[row], "Cross"))
        row++;
    CHECK(row < count);
    for (int i = 0; i < count && rl_menu_test_focus() != row; i++)
        rl_menu_nav(RL_MENU_DOWN);
    CHECK_EQ(rl_menu_test_focus(), row);
    rl_menu_nav(RL_MENU_ACCEPT);
    CHECK(rl_menu_capturing());
    rl_menu_capture("gamepad:east");
    CHECK(!rl_menu_capturing());
    rl_menu_dismiss();
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK_EQ(rl_orbis_ld64(OUT) & 0x6000, 0x4000);
    input.pads[0].buttons = 1u << RL_BTN_SOUTH;
    rl_input_publish(&input);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK_EQ(rl_orbis_ld64(OUT) & 0x6000, 0);
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
    rl_settings_test_all_layer(-1);
    rl_menu_reset();
    rl_ports_reset();
    rl_settings_reset();
}

TEST(orbis_ps5_pad_contacts_are_not_screen_touches)
{
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    rl_input_snapshot s = { .touch_count = 1, .touches = {{ .id = 9, .x = 112 }} };
    s.pads[0].connected = true;
    s.pads[0].contacts[0] = (rl_input_contact){ .down = true, .id = 23, .x = 0.5f, .y = 0.25f };
    s.pads[0].contacts[1] = (rl_input_contact){ .down = true, .id = 42, .x = 1, .y = 1 };
    rl_input_publish(&s);
    uint8_t touch[24];
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 52, touch, sizeof touch));
    CHECK_EQ(touch[0], 2);
    const uint8_t expected[24] = { [0] = 2, [8] = 0xc0, 3, 14, 1, 23, [16] = 0x7f, 7, 0x37, 4, 42 };
    CHECK(memcmp(touch, expected, sizeof touch) == 0);
    s.pads[0].contacts[0].down = false;
    rl_input_publish(&s);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 52, touch, sizeof touch));
    CHECK_EQ(touch[0], 1);
    CHECK_EQ(touch[12], 42);
    CHECK_EQ(touch[20], 0);
    s.pads[0].connected = false;
    rl_input_publish(&s);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 52, touch, sizeof touch));
    CHECK_EQ(touch[0], 0);
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

TEST(orbis_ps5_pad_motion_uses_valid_host_vectors)
{
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    const char *motion = "clVvL4ZDntw";
    rl_input_snapshot s = { .pads = {{ .connected = true, .accel_valid = true, .gyro_valid = true,
        .accel = { -10, 5, 2 }, .gyro = { -1, 2, 3 } }} };
    rl_input_publish(&s);
    float vectors[6];
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 28, vectors, sizeof vectors));
    CHECK(vectors[0] < -0.979f && vectors[0] > -0.981f);
    CHECK(vectors[1] > 0.489f && vectors[1] < 0.491f);
    CHECK(vectors[2] > 0.195f && vectors[2] < 0.197f);
    CHECK(memcmp(vectors + 3, s.pads[0].gyro, sizeof s.pads[0].gyro) == 0);
    CHECK_EQ(pad_call(motion, handle + 1, 0), 0x80920003u);
    CHECK_EQ(pad_call(motion, handle, 0), 0);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 28, vectors, sizeof vectors));
    const float idle[6] = { 0, 1 };
    CHECK(memcmp(vectors, idle, sizeof vectors) == 0);
    CHECK_EQ(pad_call(motion, handle, 1), 0);
    s.pads[0].gyro_valid = false;
    rl_input_publish(&s);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 28, vectors, sizeof vectors));
    CHECK(vectors[0] < -0.979f && vectors[3] == 0 && vectors[4] == 0 && vectors[5] == 0);
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

static uint64_t read_reports(uint64_t handle, uint64_t address, int count)
{
    uint64_t nid;
    if (!rl_orbis_nid_parse("q1cHNfGycLI", &nid))
        return UINT64_MAX;
    const rl_orbis_hle *h = rl_orbis_hle_find(nid);
    if (!h)
        return UINT64_MAX;
    rl_orbis_call k = { .mem = rl_orbis_mem(), .a = { handle, address, (uint32_t)count } };
    return h->fn(&k);
}

static uint64_t frozen_pad_clock(void) { return 12345000; }

TEST(orbis_ps5_pad_buffer_consumes_only_successful_reports)
{
    CHECK_EQ(read_reports(1, 0x400000, 1), 0x80920005u);
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    CHECK_EQ(read_reports(handle, OUT, 64), 0);
    rl_set_guest_clock(frozen_pad_clock);
    rl_input_snapshot s = { .pads = {{ .connected = true }} };
    for (unsigned i = 1; i <= 3; ++i) {
        s.pads[0].lt = (uint8_t)i;
        rl_input_publish(&s);
    }
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    uint8_t records[64 * 120 + 1];
    CHECK(rl_orbis_read(OUT, records, 120));
    CHECK_EQ(records[8], 3);
    memset(records, 0xa5, sizeof records);
    CHECK(rl_orbis_write(OUT, records, sizeof records));
    CHECK_EQ(read_reports(handle, OUT, -1), 0x80920001u);
    CHECK_EQ(read_reports(handle, OUT, 0), 0x80920001u);
    CHECK_EQ(read_reports(handle, OUT, 65), 0x80920001u);
    CHECK_EQ(read_reports(handle, 0, 1), 0x80920001u);
    CHECK_EQ(read_reports(handle + 1, OUT, 1), 0x80920003u);
    CHECK_EQ(read_reports(handle, OUT + 0x4000 - 120, 2), 0x80920001u);
    CHECK_EQ(read_reports(handle, OUT, 1), 1);
    CHECK(rl_orbis_read(OUT, records, 121));
    CHECK_EQ(records[8], 1);
    CHECK_EQ(records[120], 0xa5);
    uint64_t first, second, third;
    memcpy(&first, records + 80, 8);
    CHECK_EQ(read_reports(handle, OUT, 64), 2);
    CHECK(rl_orbis_read(OUT, records, 241));
    CHECK_EQ(records[8], 2);
    CHECK_EQ(records[128], 3);
    CHECK_EQ(records[240], 0xa5);
    memcpy(&second, records + 80, 8);
    memcpy(&third, records + 200, 8);
    CHECK_EQ(first, 12345);
    CHECK(first < second && second < third);
    CHECK_EQ(read_reports(handle, OUT, 1), 0);
    for (unsigned i = 1; i <= 65; ++i) {
        s.pads[0].lt = (uint8_t)i;
        rl_input_publish_mouse(&s, 0);
    }
    CHECK_EQ(read_reports(handle, OUT, 64), 64);
    CHECK(rl_orbis_read(OUT, records, sizeof records));
    for (unsigned i = 0; i < 64; ++i) {
        CHECK_EQ(records[i * 120 + 8], i + 2);
        uint64_t stamp;
        memcpy(&stamp, records + i * 120 + 80, 8);
        CHECK(stamp > third);
        third = stamp;
    }
    rl_set_guest_clock(NULL);
    CHECK_EQ(records[64 * 120], 0xa5);
    rl_input_publish(&s);
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    const uint64_t next = pad_call("xk0AcarP3V4", 1, 0);
    CHECK_EQ(read_reports(handle, OUT, 1), 0x80920003u);
    CHECK_EQ(read_reports(next, OUT, 1), 0);
    CHECK_EQ(pad_call("6ncge5+l5Qs", next, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

TEST(orbis_ps4_pad_standard_input_profile)
{
    const char *standard[] = { "hv1luiJrqQM", "xk0AcarP3V4", "6ncge5+l5Qs", "YndgXqQVV7c", "q1cHNfGycLI", "clVvL4ZDntw", "rIZnR6eSpvk" };
    for (unsigned i = 0; i < sizeof standard / sizeof standard[0]; ++i) {
        uint64_t nid;
        CHECK(rl_orbis_nid_parse(standard[i], &nid));
        const rl_orbis_hle *entry = rl_orbis_hle_find(nid);
        CHECK(entry && entry->profiles == RL_ORBIS_HLE_BOTH);
        CHECK(entry->library && !strcmp(entry->library, "libScePad"));
    }
    uint64_t nid;
    CHECK(rl_orbis_nid_parse("gjP9-KQzoUk", &nid));
    const rl_orbis_hle *info = rl_orbis_hle_find(nid);
    CHECK(info && info->profiles == RL_ORBIS_HLE_PS5);
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    rl_input_publish(&(rl_input_snapshot){ .pads = {{ .connected = true, .buttons = 1u << RL_BTN_SOUTH }} });
    CHECK_EQ(read_reports(handle, OUT, 1), 1);
    uint8_t state[120];
    CHECK(rl_orbis_read(OUT, state, sizeof state));
    CHECK_EQ(state[1], 0x40);
    CHECK_EQ(state[76], 1);
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

TEST(orbis_ps5_pad_deadband_filters_each_axis_at_publication)
{
    const char *set = "r44mAxdSG+U";
    CHECK_EQ(pad_call(set, 1, 1), 0x80920005u);
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    const rl_input_snapshot sample = { .pads = {{ .connected = true, .gyro_valid = true,
        .gyro = { -0.017f, 0.017f, -0.018f } }} };
    CHECK_EQ(pad_call(set, handle + 1, 1), 0x80920003u);
    rl_input_publish(&sample);
    CHECK_EQ(pad_call(set, handle, 1), 0);
    rl_input_publish(&sample);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    float velocity[3];
    const float filtered[] = { 0, 0, -0.018f };
    CHECK(rl_orbis_read(OUT + 40, velocity, sizeof velocity));
    CHECK(!memcmp(velocity, filtered, sizeof velocity));
    CHECK_EQ(pad_call(set, handle, 0), 0);
    CHECK_EQ(read_reports(handle, OUT, 2), 2);
    CHECK(rl_orbis_read(OUT + 40, velocity, sizeof velocity));
    CHECK(!memcmp(velocity, sample.pads[0].gyro, sizeof velocity));
    CHECK(rl_orbis_read(OUT + 160, velocity, sizeof velocity));
    CHECK(!memcmp(velocity, filtered, sizeof velocity));
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 40, velocity, sizeof velocity));
    CHECK(!memcmp(velocity, sample.pads[0].gyro, sizeof velocity));
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

static uint64_t motion_time;
static uint64_t motion_clock(void) { return motion_time; }

TEST(orbis_ps5_pad_orientation_advances_once_per_gyro_publication)
{
    const char *reset = "rIZnR6eSpvk";
    CHECK_EQ(pad_call(reset, 1, 0), 0x80920005u);
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    const float identity[4] = { 0, 0, 0, 1 };
    float q[4], saved[4];
    rl_input_snapshot sample = { .pads = {{ .connected = true, .gyro_valid = true, .gyro = { 0, 2, 0 } }} };
    motion_time = 1000000000;
    rl_set_guest_clock(motion_clock);
    rl_input_publish(&sample);
    motion_time += 100000000;
    rl_input_publish(&sample);
    CHECK_EQ(pad_call(reset, handle + 1, 0), 0x80920003u);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 12, saved, sizeof saved));
    CHECK(saved[0] == 0 && saved[1] == 0 && saved[2] > 0.0995f && saved[2] < 0.0996f);
    CHECK(saved[3] > 0.995f && saved[3] < 0.9951f);
    motion_time += 100000000;
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 12, q, sizeof q));
    CHECK(!memcmp(q, saved, sizeof q));
    CHECK_EQ(pad_call(reset, handle, 0), 0);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 12, q, sizeof q));
    CHECK(!memcmp(q, identity, sizeof q));
    CHECK_EQ(read_reports(handle, OUT, 2), 2);
    CHECK(rl_orbis_read(OUT + 12, q, sizeof q));
    CHECK(!memcmp(q, identity, sizeof q));
    CHECK(rl_orbis_read(OUT + 132, q, sizeof q));
    CHECK(!memcmp(q, saved, sizeof q));
    sample.pads[0].gyro[1] = 0;
    sample.pads[0].gyro[2] = -2;
    rl_input_publish(&sample);
    motion_time += 100000000;
    rl_input_publish(&sample);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 12, q, sizeof q));
    CHECK(q[1] == -saved[2] && q[2] == 0 && q[3] == saved[3]);
    CHECK_EQ(pad_call("clVvL4ZDntw", handle, 0), 0);
    motion_time += 100000000;
    CHECK_EQ(pad_call("clVvL4ZDntw", handle, 1), 0);
    rl_input_publish(&sample);
    rl_set_guest_clock(NULL);
    CHECK_EQ(pad_call("YndgXqQVV7c", handle, OUT), 0);
    CHECK(rl_orbis_read(OUT + 12, q, sizeof q));
    CHECK(!memcmp(q, identity, sizeof q));
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_input_publish(&(rl_input_snapshot){0});
}

static jmp_buf mode_stop;
static bool refused_mode;

static void catch_mode_stop(const char *kind, const char *text)
{
    refused_mode = !strcmp(kind, "orbis-pad") && strstr(text, "scePadSetVibrationMode");
    longjmp(mode_stop, 1);
}

static void check_mode_stop(uint64_t handle, unsigned mode)
{
    refused_mode = false;
    rl_orbis_set_stop_hook(catch_mode_stop);
    if (!setjmp(mode_stop))
        (void)pad_call("W2G-yoyMF5U", handle, mode);
    rl_orbis_set_stop_hook(NULL);
    CHECK(refused_mode);
}

TEST(orbis_ps5_pad_vibration_mode_only_admits_standard_rumble)
{
    const char *mode = "W2G-yoyMF5U";
    CHECK_EQ(pad_call(mode, 1, 2), 0x80920005u);
    enum { OUT = 0x400000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(OUT, 0x4000, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    CHECK_EQ(pad_call("hv1luiJrqQM", 0, 0), 0);
    const uint64_t handle = pad_call("xk0AcarP3V4", 1, 0);
    CHECK(handle && handle <= INT32_MAX);
    CHECK_EQ(pad_call(mode, handle + 1, 2), 0x80920003u);
    CHECK_EQ(pad_call(mode, handle, 0), 0x80920001u);
    CHECK_EQ(pad_call(mode, handle, UINT32_MAX), 0x80920001u);
    check_mode_stop(handle, 1);
    check_mode_stop(handle, 3);
    CHECK_EQ(pad_call(mode, handle, 2), 0);
    static const rl_pad_hw actuator = { .output = accept_feedback };
    rl_pad_hw_set(&actuator);
    const uint8_t motors[] = { 7, 33 };
    CHECK(rl_orbis_write(OUT, motors, sizeof motors));
    CHECK_EQ(pad_call("yFVnOdGxvZY", handle, OUT), 0);
    CHECK_EQ(sent_kind, RL_PAD_OUTPUT_RUMBLE);
    CHECK_EQ(sent_bytes, sizeof motors);
    CHECK(!memcmp(sent, motors, sizeof motors));
    CHECK_EQ(pad_call("6ncge5+l5Qs", handle, 0), 0);
    rl_pad_hw_set(NULL);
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

    const rl_control_decl cross = { "cross", RL_CONTROL_BUTTON, "gamepad:south", NULL };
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

    const uint8_t feedback[8] = { 192, 64, 16, 0, 0, 0, 0, 0 };
    CHECK(rl_orbis_write(OUT + 512, feedback, sizeof feedback));
    CHECK_EQ(pad_call("yFVnOdGxvZY", handle, OUT + 512), 0);
    CHECK_EQ(pad_call("RR4novUEENY", handle, OUT + 512), 0);
    CHECK_EQ(pad_call("DscD1i9HX1w", handle, 0), 0);
    const uint8_t trigger[120] = {[0] = 1, [8] = 1, [16] = 3, [17] = 5};
    CHECK(rl_orbis_write(OUT + 640, trigger, sizeof trigger));
    CHECK_EQ(pad_call("2JgFB2n9oUM", handle, OUT + 640), 0);
    uint8_t unchanged[sizeof feedback];
    CHECK(rl_orbis_read(OUT + 512, unchanged, sizeof unchanged));
    CHECK(memcmp(unchanged, feedback, sizeof feedback) == 0);

    static const rl_pad_hw actuator = { .output = accept_feedback };
    rl_pad_hw_set(&actuator);
    CHECK_EQ(pad_call("yFVnOdGxvZY", handle, OUT + 512), 0);
    CHECK_EQ(sent_player, 0);
    CHECK_EQ(sent_kind, RL_PAD_OUTPUT_RUMBLE);
    CHECK_EQ(sent[0], 192);
    CHECK_EQ(sent[1], 64);
    CHECK_EQ(sent[2], 0);
    CHECK_EQ(pad_call("RR4novUEENY", handle, OUT + 512), 0);
    CHECK_EQ(sent_kind, RL_PAD_OUTPUT_LED);
    CHECK_EQ(sent_bytes, 3);
    CHECK(memcmp(sent, feedback, sent_bytes) == 0);
    CHECK_EQ(pad_call("DscD1i9HX1w", handle, 0), 0);
    CHECK_EQ(sent_kind, RL_PAD_OUTPUT_LED);
    CHECK_EQ(sent_bytes, 3);
    CHECK(memcmp(sent, (uint8_t[3]){0}, sent_bytes) == 0);
    CHECK_EQ(pad_call("2JgFB2n9oUM", handle, OUT + 640), 0);
    CHECK_EQ(sent_kind, RL_PAD_OUTPUT_EFFECT);
    const uint8_t report[47] = { [0] = 0x08, [21] = 0x21, [22] = 0xf8, [23] = 0x03, [25] = 0x48, [26] = 0x92, [27] = 0x24 };
    CHECK_EQ(sent_bytes, sizeof report);
    CHECK(memcmp(sent, report, sizeof report) == 0);
    const uint8_t bad_mode = 255;
    CHECK(rl_orbis_write(OUT + 648, &bad_mode, 1));
    CHECK_EQ(pad_call("2JgFB2n9oUM", handle, OUT + 640), 0);
    CHECK(memcmp(sent, report, sizeof report) == 0);
    CHECK_EQ(pad_call("2JgFB2n9oUM", handle, OUT + 0x3fff), 0x80920001u);
    CHECK_EQ(pad_call("znaWI0gpuo8", handle, OUT + 0x3fff), 0x80920001u);
    CHECK_EQ(pad_call("znaWI0gpuo8", handle, OUT + 512), 0x80920101u);
    const uint8_t unavailable[3] = {1, 2, 3};
    CHECK(rl_orbis_write(OUT + 768, unavailable, sizeof unavailable));
    CHECK_EQ(pad_call("RR4novUEENY", handle, OUT + 768), 0);
    CHECK_EQ(pad_call("yFVnOdGxvZY", handle, OUT + 769), 0);
    CHECK(rl_orbis_read(OUT + 512, unchanged, sizeof unchanged));
    CHECK(memcmp(unchanged, feedback, sizeof feedback) == 0);
    CHECK_EQ(pad_call(close, handle, 0), 0);
    CHECK_EQ(sent_kind, RL_PAD_OUTPUT_CLEAR);
    rl_pad_hw_set(NULL);
    CHECK_EQ(pad_call(read, handle, OUT), 0x80920003u);
    CHECK_EQ(pad_call(close, handle, 0), 0x80920003u);
    rl_ports_script_reset();
    rl_ports_reset();
    rl_input_publish(&(rl_input_snapshot){0});
}
