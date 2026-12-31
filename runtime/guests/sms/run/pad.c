/**
 * @file pad.c
 * @brief The names of the controls a pad's input mask bits stand for, shared
 * by the native program and the WebAssembly host.
 */
#include "smsmain.h"
#include "msxkeys.h"
#include <relift/menu.h>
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

extern const rl_port_decl rl_sms_ports[];
extern const uint32_t rl_sms_ports_count;
extern const rl_port_decl rl_sg1000_ports[];
extern const uint32_t rl_sg1000_ports_count;
extern const rl_port_decl rl_cv_ports[];
extern const uint32_t rl_cv_ports_count;
extern const rl_port_decl rl_msx1_ports[];
extern const uint32_t rl_msx1_ports_count;

typedef struct pad {
    rl_control_ref ref[SMS_PAD_CONTROLS];
    bool resolved;
    const char *start;
    sms_system system;
    bool genesis_slot;
    rl_control_ref key[SMS_MSX_KEY_COUNT];
    bool keys_resolved;
} pad;

static uint32_t read_pad(void *user)
{
    pad *p = user;
    if (!p->resolved) {
        p->resolved = true;
        for (unsigned i = 0; i < SMS_PAD_CONTROLS; i++) {
            if (p->genesis_slot) {
                p->ref[i] = sms_genesis_slot_pad_ref(i);
            } else {
                const char *n = sms_pad_control(p->system, p->start, i);
                p->ref[i] = n ? rl_ports_find(sms_pad_port(p->system, i), n) : RL_PORT_NONE;
            }
        }
    }
    uint32_t mask = 0;
    for (unsigned i = 0; i < SMS_PAD_CONTROLS; i++)
        if (p->ref[i] != RL_PORT_NONE && rl_ports_read(p->ref[i]) >= 0.5f)
            mask |= 1u << i;
    return mask;
}

static void read_keys(void *user, uint8_t rows[SMS_PPI_ROWS])
{
    pad *p = user;
    if (!p->keys_resolved) {
        p->keys_resolved = true;
        for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
            p->key[i] = rl_ports_find("keyboard", sms_msx_key_id(i));
    }
    for (unsigned i = 0; i < SMS_MSX_KEY_COUNT; i++)
        if (p->key[i] != RL_PORT_NONE && rl_ports_read(p->key[i]) >= 0.5f)
            sms_msx_key_press(rows, i);
}

bool sms_declare_controls(sms_system system)
{
    rl_menu_full_keyboard(system == SMS_SYSTEM_MSX1);
    if (system == SMS_SYSTEM_CV)
        return rl_ports_declare(rl_cv_ports, rl_cv_ports_count);
    if (system == SMS_SYSTEM_MSX1)
        return rl_ports_declare(rl_msx1_ports, rl_msx1_ports_count);
    if (sms_system_tms(system))
        return rl_ports_declare(rl_sg1000_ports, rl_sg1000_ports_count);
    if (system == SMS_SYSTEM_GG)
        return sms_declare_gg_pad();
    return rl_ports_declare(rl_sms_ports, rl_sms_ports_count);
}

bool sms_declare_program_controls(const rl_sms_program *program)
{
    if (program->system != SMS_SYSTEM_MS || !program->genesis_slot)
        return sms_declare_controls(program->system);
    sms_genesis_slot_declare_controls();
    rl_menu_full_keyboard(false);
    return true;
}

void sms_attach_controls(const rl_sms_program *program)
{
    static pad p;
    p = (pad){.start = program->system == SMS_SYSTEM_GG ? "start" : "pause", .system = program->system,
              .genesis_slot = program->system == SMS_SYSTEM_MS && program->genesis_slot};
    rl_sms_input(read_pad, &p);
    rl_sms_keys(p.system == SMS_SYSTEM_MSX1 ? read_keys : NULL, &p);
}
