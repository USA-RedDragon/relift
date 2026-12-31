/** @file port-input.c
 * @brief The browser keyboard wire against desktop port declarations and effective bindings.
 */
#include "menu_devices.h"
#include "../../../guests/vectrex/run/vectrexmain.c"
#include <assert.h>

bool rl_settings_port_default(rl_setting_def *def, const char *text, char **selected)
{
    (void)def;
    *selected = strdup(text ? text : "");
    return *selected != NULL;
}
uint64_t rl_frame_count(void) { return 0; }
bool rl_ports_script_value(const char *p, const char *c, float *v) { (void)p; (void)c; (void)v; return false; }

static void check(const rl_port_decl *ports, uint32_t count, const char *id, const char *label)
{
    rl_ports_reset();
    assert(rl_ports_declare(ports, count));
    rl_control_ref ref = rl_ports_find(ports->id, id);
    assert(ref != RL_PORT_NONE);
    rl_input_snapshot s = {0};
    uint8_t key[16] = {RL_WIRE_HID_KEY, 0, 0, 0, 29, 0, 0, 0, 1};
    rl_wire_keyboard(&s, key, true);
    assert(rl_ports_eval(ref, &s) == 1);
    char text[16384];
    rl_ports_key_legend(text, sizeof text);
    assert(strstr(text, label));
    key[8] = 0;
    rl_wire_keyboard(&s, key, true);
    assert(rl_ports_eval(ref, &s) == 0);
    puts(ports->kind);
}

#define CHECK(prefix, id, label) do { \
    extern const rl_port_decl prefix##_ports[]; \
    extern const uint32_t prefix##_ports_count; \
    check(prefix##_ports, prefix##_ports_count, id, label); \
} while (0)

int main(void)
{
    CHECK(rl_gb, "b", "B: Z");
    CHECK(rl_gbc, "b", "B: Z");
    CHECK(rl_gba, "b", "B: Z");
    CHECK(rl_n64, "b", "B: Z");
    CHECK(rl_sms, "1", "Button 1: Z");
    CHECK(rl_gg, "1", "Button 1: Z");
    CHECK(rl_sg1000, "1", "Button 1: Z");
    CHECK(rl_cv, "fire", "Left fire button: Z");
    CHECK(rl_msx1, "a", "Trigger A: Z");
    CHECK(rl_nds, "b", "B: Z");
    CHECK(md, "a", "A: Z");
    check(vectrex_ports, 2, "button1", "Button 1: Z");
    CHECK(sv, "b", "B: Z");
    assert(rl_ports_apply_setting("bind.pad.b", "key:f,key:g"));
    rl_control_ref ref = rl_ports_find("pad", "b");
    rl_input_snapshot s = {0};
    uint8_t key[16] = {RL_WIRE_HID_KEY, 0, 0, 0, 29, 0, 0, 0, 1};
    rl_wire_keyboard(&s, key, true);
    assert(rl_ports_eval(ref, &s) == 0);
    key[4] = 9;
    rl_wire_keyboard(&s, key, true);
    assert(rl_ports_eval(ref, &s) == 1);
    char text[512];
    rl_ports_key_legend(text, sizeof text);
    assert(!strcmp(text, "D-pad right: Right · D-pad left: Left · D-pad down: Down · D-pad up: Up · "
                         "B: F, G · A: X · Select: Right shift · Start: Enter"));
    puts(text);
    rl_ports_reset();
    return 0;
}
