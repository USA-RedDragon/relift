/**
 * @file pad.c
 * @brief The names of the controls a pad's input mask bits stand for, shared
 * by the native program and the WebAssembly host.
 */
#include "smsmain.h"
#include <relift/touchpad.h>

extern const rl_port_decl rl_gg_ports[];
extern const uint32_t rl_gg_ports_count;

bool sms_declare_gg_pad(void)
{
    return rl_ports_declare(rl_gg_ports, rl_gg_ports_count) && rl_touchpad_attach(rl_gg_ports, "gg", 160, 144, NULL);
}

static const char *const button_names[8] = {"up", "down", "left", "right", "1", "2", NULL, "reset"};

const char *sms_pad_control(sms_system system, const char *start, unsigned bit)
{
    if (system == SMS_SYSTEM_MSX1) {
        static const char *const stick[6] = {"up", "down", "left", "right", "a", "b"};
        if (bit < 6)
            return stick[bit];
        return bit >= 8 && bit < 14 ? stick[bit - 8u] : NULL;
    }
    if (system == SMS_SYSTEM_SG && bit >= 8 && bit < 14)
        return button_names[bit - 8u];
    if (system != SMS_SYSTEM_CV)
        return bit < 8 ? (bit == 6 ? start : button_names[bit]) : NULL;
    static const char *const names[20] = {"up", "down", "left", "right", "fire", "fire2", NULL, NULL, "k0", "k1",
                                          "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9", "kstar", "kpound"};
    return bit < 20 ? names[bit] : NULL;
}

const char *sms_pad_port(sms_system system, unsigned bit)
{
    return (system == SMS_SYSTEM_MSX1 || system == SMS_SYSTEM_SG) && bit >= 8 ? "p2" : "p1";
}

extern const rl_port_decl md_ports[];
extern const uint32_t md_ports_count;

void sms_genesis_slot_declare_controls(void)
{
    static const rl_control_decl controls[] = {
        {"pause", RL_CONTROL_BUTTON, "key:p", "Pause"},
        {"reset", RL_CONTROL_BUTTON, "key:backspace", "Reset"},
    };
    const rl_port_decl panel = {md_ports[0].id, md_ports[0].kind, 2, controls};
    rl_ports_declare(md_ports, md_ports_count);
    rl_ports_declare(&panel, 1);
}

rl_control_ref sms_genesis_slot_pad_ref(unsigned bit)
{
    static const char *const names[] = {"up", "down", "left", "right", "b", "c", "a", "start"};
    if (bit < 6)
        return rl_ports_find("p1", names[bit]);
    if (bit < 8)
        return rl_ports_find("p1", bit == 6 ? "pause" : "reset");
    if (bit < 16)
        return rl_ports_find("p2", names[bit - 8]);
    if (bit < 18)
        return rl_ports_find("p1", names[bit - 10]);
    return RL_PORT_NONE;
}
