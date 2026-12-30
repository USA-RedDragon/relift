/**
 * @file si.c
 * @brief Serial interface: wired controllers, command RAM and polled input.
 */
#include "gc_int.h"
#include "input_sample.h"
#include <relift/pad_audio.h>
#include <relift/ports.h>

/* Button order follows the two wire bytes, least significant bit first.
 * Position 7 is the origin flag; positions 5/6 are trigger clicks. */
static const rl_control_decl controls[] = {
    {"left", RL_CONTROL_BUTTON, "gamepad:dpad_left", "D-pad left"}, {"right", RL_CONTROL_BUTTON, "gamepad:dpad_right", "D-pad right"},
    {"down", RL_CONTROL_BUTTON, "gamepad:dpad_down", "D-pad down"}, {"up", RL_CONTROL_BUTTON, "gamepad:dpad_up", "D-pad up"},
    {"z", RL_CONTROL_BUTTON, "gamepad:right_shoulder", "Z"}, {"r", RL_CONTROL_TRIGGER, "gamepad:right_trigger", "R"},
    {"l", RL_CONTROL_TRIGGER, "gamepad:left_trigger", "L"}, {"stick_x", RL_CONTROL_AXIS, "gamepad:left_x", "Control Stick horizontal"},
    {"a", RL_CONTROL_BUTTON, "gamepad:south,key:x", "A"}, {"b", RL_CONTROL_BUTTON, "gamepad:west,key:z", "B"},
    {"x", RL_CONTROL_BUTTON, "gamepad:east", "X"}, {"y", RL_CONTROL_BUTTON, "gamepad:north", "Y"},
    {"start", RL_CONTROL_BUTTON, "gamepad:start,key:enter", "Start"}, {"stick_y", RL_CONTROL_AXIS, "gamepad:left_y", "Control Stick vertical"},
    {"c_x", RL_CONTROL_AXIS, "gamepad:right_x", "C-stick horizontal"}, {"c_y", RL_CONTROL_AXIS, "gamepad:right_y", "C-stick vertical"},
};

static const char *const ports[] = {"p1", "p2", "p3", "p4"};

enum { POLL = 12, CSR = 13, SR = 14, BUF = 32 };

static void sample(rl_gc *m, rl_input_snapshot *s)
{
    if (!m->si.ready) {
        for (unsigned i = 0; i < 4; ++i) {
            rl_port_decl pad = {ports[i], "GameCube", 16, controls};
            if (rl_ports_find(ports[i], "a") == RL_PORT_NONE)
                rl_ports_declare(&pad, 1);
            for (unsigned j = 0; j < 16; j++)
                m->si.refs[i][j] = rl_ports_find(ports[i], controls[j].id);
        }
        m->si.ready = true;
    }
    rl_ports_script_frame(m->now / rl_gc_ticks(m, RL_GC_VI_FIELD));
    rl_gc_input_sample(s);
}

static uint32_t stick(float v) { return 128 + (int)(127 * v); }

static void packet(rl_gc *m, const rl_input_snapshot *s, unsigned ch, unsigned mode, uint32_t *out)
{
    float v[16];
    uint32_t buttons = 0x80;
    for (unsigned i = 0; i < 16; i++) {
        v[i] = rl_ports_eval(m->si.refs[ch][i], s);
        if (i < 13 && i != 7 && v[i] >= 0.9f)
            buttons |= 1u << i;
    }
    out[0] = buttons << 16 | stick(v[7]) << 8 | stick(v[13]);
    uint32_t x = stick(v[14]), y = stick(v[15]);
    uint32_t l = (uint32_t)(255 * v[6] + 0.5f), r = (uint32_t)(255 * v[5] + 0.5f);
    uint32_t ab = (v[8] ? 0xff00u : 0) | (v[9] ? 0xffu : 0);
    uint32_t ab4 = ((ab >> 8) & 0xf0) | ((ab >> 4) & 15);
    uint32_t xy4 = (x & 0xf0) | (y >> 4), lr4 = (l & 0xf0) | (r >> 4);
    switch (mode & 7) {
    case 1: out[1] = xy4 << 24 | l << 16 | r << 8 | ab4; break;
    case 2: out[1] = xy4 << 24 | lr4 << 16 | ab; break;
    case 3: out[1] = x << 24 | y << 16 | l << 8 | r; break;
    case 4: out[1] = x << 24 | y << 16 | ab; break;
    default: out[1] = x << 24 | y << 16 | lr4 << 8 | ab4; break;
    }
}

static void motor(rl_gc *m, unsigned ch, uint32_t cmd)
{
    if ((cmd >> 16 & 255) != 0x40)
        return;
    bool on = (cmd & 3) == 1;
    if (on == m->si.motor[ch])
        return;
    m->si.motor[ch] = on;
    rl_haptic h = {on ? 1.0f : 0.0f, 160, 0, 320};
    rl_pad_haptics(ch, 0, &h);
}

static void transfer(rl_gc *m)
{
    uint32_t *r = m->si.reg;
    unsigned ch = r[CSR] >> 1 & 3, cmd = r[BUF] >> 24;
    rl_input_snapshot s;
    sample(m, &s);
    r[CSR] = (r[CSR] & ~0x20000001u) | 0x80000000u;
    if (!s.pads[ch].connected) {
        r[CSR] |= 0x20000000;
        r[SR] |= 0x08000000u >> (8 * ch);
    } else if (cmd == 0 || cmd == 0xff) {
        r[BUF] = 0x09000000; /* standard wired pad */
    } else if (cmd == 0x41 || cmd == 0x42) {
        r[BUF] = 0x00008080; /* origin: sticks centered, buttons and triggers released */
        r[BUF + 1] = 0x80800000;
        r[BUF + 2] = 0;
    } else if (cmd == 0x40) {
        motor(m, ch, r[BUF] >> 8);
        packet(m, &s, ch, r[BUF] >> 16, r + BUF);
    } else {
        r[CSR] |= 0x20000000;
        r[SR] |= 0x01000000u >> (8 * ch);
    }
}

void rl_gc_si_update(rl_gc *m)
{
    if (!m->si.next || m->now < m->si.next)
        return;
    uint32_t *r = m->si.reg;
    unsigned lines = r[POLL] >> 16 & 1023;
    uint64_t period = rl_gc_ticks(m, lines ? lines * 2 * RL_GC_VI_HALF_LINE : RL_GC_VI_FIELD);
    m->si.next = m->now + period - (m->now - m->si.next) % period;
    rl_input_snapshot s;
    sample(m, &s);
    for (unsigned i = 0; i < 4; i++) {
        if (!(r[POLL] & (0x80u >> i)))
            continue;
        if (s.pads[i].connected) {
            packet(m, &s, i, r[3 * i] >> 8, r + 3 * i + 1);
            r[SR] |= 0x20000000u >> (8 * i);
            r[CSR] |= 0x10000000;
        } else {
            r[SR] |= 0x08000000u >> (8 * i);
        }
    }
}

uint32_t rl_gc_si_read(rl_gc *m, unsigned i)
{
    uint32_t *r = m->si.reg;
    if (i < POLL && i % 3) {
        r[SR] &= ~(0x20000000u >> (8 * (i / 3)));
        if (!(r[SR] & 0x20202020))
            r[CSR] &= ~0x10000000u;
    }
    return r[i];
}

void rl_gc_si_write(rl_gc *m, unsigned i, uint32_t v)
{
    uint32_t *r = m->si.reg;
    if (i == CSR) {
        r[CSR] = (r[CSR] & 0xb0000000u & ~(v & 0x90000000u)) | (v & 0x487f7f07u);
        if (v & 1)
            transfer(m);
    } else if (i == SR) {
        r[SR] &= ~(v & 0x0f0f0f0fu);
        if (v & 0x80000000u)
            for (unsigned ch = 0; ch < 4; ch++)
                motor(m, ch, r[3 * ch]);
    } else {
        r[i] = v;
        if (i == POLL)
            m->si.next = (v & 0xf0) ? m->now + 1 : 0;
    }
}