/**
 * @file ikbd.c
 * @brief The IKBD's documented protocol, answered at the byte level.
 */
#include "ikbd.h"

#include <stdlib.h>

#define NS_PER_S 1000000000u

static unsigned bcd_to_bin(uint8_t v) { return (unsigned)(v >> 4) * 10u + (v & 15u); }
static uint8_t bin_to_bcd(unsigned n) { return (uint8_t)((n / 10u) << 4 | (n % 10u)); }

static void put(rl_ikbd *k, uint8_t b)
{
    if (k->count < RL_IKBD_FIFO) {
        k->fifo[(k->head + k->count) % RL_IKBD_FIFO] = b;
        k->count++;
    }
}

static void tod_tick(rl_ikbd *k)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned sec = bcd_to_bin(k->tod[5]) + 1u;
    unsigned min = bcd_to_bin(k->tod[4]);
    unsigned hour = bcd_to_bin(k->tod[3]);
    unsigned day = bcd_to_bin(k->tod[2]);
    unsigned mon = bcd_to_bin(k->tod[1]);
    unsigned year = bcd_to_bin(k->tod[0]);
    if (sec >= 60u) {
        sec = 0;
        min++;
    }
    if (min >= 60u) {
        min = 0;
        hour++;
    }
    if (hour >= 24u) {
        hour = 0;
        day++;
    }
    unsigned mi = mon >= 1u && mon <= 12u ? mon - 1u : 0u;
    unsigned dim = days[mi] + (mi == 1u && year % 4u == 0u ? 1u : 0u);
    if (day > dim) {
        day = 1;
        mon++;
    }
    if (mon > 12u) {
        mon = 1;
        year = (year + 1u) % 100u;
    }
    k->tod[0] = bin_to_bcd(year);
    k->tod[1] = bin_to_bcd(mon);
    k->tod[2] = bin_to_bcd(day);
    k->tod[3] = bin_to_bcd(hour);
    k->tod[4] = bin_to_bcd(min);
    k->tod[5] = bin_to_bcd(sec);
}

static void tod_advance(rl_ikbd *k, uint64_t ns)
{
    while (ns >= k->tod_at + NS_PER_S) {
        tod_tick(k);
        k->tod_at += NS_PER_S;
    }
}

static void soft_reset(rl_ikbd *k)
{
    k->count = 0;
    k->head = 0;
    k->cmd = k->have = k->want = 0;
    k->mouse_mode = RL_IKBD_MOUSE_RELATIVE;
    k->mouse_off = false;
    k->joy_mode = RL_IKBD_JOY_EVENT;
    k->joy_rate = 0;
    k->btn_action = 0;
    k->th[0] = k->th[1] = 1;
    k->scale[0] = k->scale[1] = 1;
    k->delta[0] = k->delta[1] = 1;
    k->abs_max[0] = k->abs_max[1] = 0xFFFFu;
    k->abs_pos[0] = k->abs_pos[1] = 0;
    k->origin_top = false;
    k->acc[0] = k->acc[1] = 0;
    k->buttons = 0;
    k->btn_events = 0;
    k->btn_changed = false;
    k->joy[0] = k->joy[1] = 0;
    k->paused = false;
}

void rl_ikbd_reset(rl_ikbd *k, uint64_t ns)
{
    memset(k, 0, sizeof *k);
    soft_reset(k);
    k->tod[0] = 0x86;
    k->tod[1] = 0x01;
    k->tod[2] = 0x01;
    k->tod_at = ns;
    k->next_tx = ns;
    k->reset_pending = true;
    k->reset_at = ns + RL_IKBD_RESET_NS;
}

static void report_abs(rl_ikbd *k)
{
    put(k, 0xF7);
    put(k, k->btn_events);
    put(k, (uint8_t)(k->abs_pos[0] >> 8));
    put(k, (uint8_t)k->abs_pos[0]);
    put(k, (uint8_t)(k->abs_pos[1] >> 8));
    put(k, (uint8_t)k->abs_pos[1]);
    k->btn_events = 0;
}

static void status8(rl_ikbd *k, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e, uint8_t f, uint8_t g)
{
    put(k, 0xF6);
    put(k, a);
    put(k, b);
    put(k, c);
    put(k, d);
    put(k, e);
    put(k, f);
    put(k, g);
}

static void mouse_flush(rl_ikbd *k)
{
    if (k->mouse_off) {
        k->acc[0] = k->acc[1] = 0;
        k->btn_changed = false;
        return;
    }
    if (k->mouse_mode == RL_IKBD_MOUSE_RELATIVE) {
        unsigned tx = k->th[0] ? k->th[0] : 1u;
        unsigned ty = k->th[1] ? k->th[1] : 1u;
        for (unsigned i = 0; i < 64u; i++) {
            int32_t ax = k->acc[0], ay = k->acc[1];
            bool move = (unsigned)abs(ax) >= tx || (unsigned)abs(ay) >= ty;
            if (!k->btn_changed && !move)
                break;
            int32_t dx = ax > 127 ? 127 : ax < -128 ? -128 : ax;
            int32_t dy = ay > 127 ? 127 : ay < -128 ? -128 : ay;
            put(k, (uint8_t)(0xF8u | (k->buttons & 3u)));
            put(k, (uint8_t)dx);
            put(k, (uint8_t)dy);
            k->acc[0] -= dx;
            k->acc[1] -= dy;
            k->btn_changed = false;
        }
    } else if (k->mouse_mode == RL_IKBD_MOUSE_ABSOLUTE) {
        for (unsigned a = 0; a < 2; a++) {
            int32_t d = k->acc[a] * (int32_t)(k->scale[a] ? k->scale[a] : 1u);
            if (a == 1 && !k->origin_top)
                d = -d;
            int32_t p = (int32_t)k->abs_pos[a] + d;
            p = p < 0 ? 0 : p > (int32_t)k->abs_max[a] ? (int32_t)k->abs_max[a] : p;
            k->abs_pos[a] = (uint16_t)p;
            k->acc[a] = 0;
        }
        if (k->btn_changed) {
            bool press = (k->btn_action & 1u) && (k->btn_events & 0x05u);
            bool release = (k->btn_action & 2u) && (k->btn_events & 0x0Au);
            if (press || release)
                report_abs(k);
            k->btn_changed = false;
        }
    } else {
        unsigned dx = k->delta[0] ? k->delta[0] : 1u;
        unsigned dy = k->delta[1] ? k->delta[1] : 1u;
        for (unsigned i = 0; i < 64u && k->acc[0] >= (int32_t)dx; i++) {
            put(k, 0x4D);
            put(k, 0xCD);
            k->acc[0] -= (int32_t)dx;
        }
        for (unsigned i = 0; i < 64u && k->acc[0] <= -(int32_t)dx; i++) {
            put(k, 0x4B);
            put(k, 0xCB);
            k->acc[0] += (int32_t)dx;
        }
        for (unsigned i = 0; i < 64u && k->acc[1] >= (int32_t)dy; i++) {
            put(k, 0x50);
            put(k, 0xD0);
            k->acc[1] -= (int32_t)dy;
        }
        for (unsigned i = 0; i < 64u && k->acc[1] <= -(int32_t)dy; i++) {
            put(k, 0x48);
            put(k, 0xC8);
            k->acc[1] += (int32_t)dy;
        }
        k->btn_changed = false;
    }
}

static int arg_len(uint8_t c)
{
    switch (c) {
    case 0x80:
    case 0x07:
    case 0x17:
        return 1;
    case 0x09:
        return 4;
    case 0x0A:
    case 0x0B:
    case 0x0C:
    case 0x21:
    case 0x22:
        return 2;
    case 0x0E:
        return 5;
    case 0x19:
    case 0x1B:
        return 6;
    case 0x20:
        return 3;
    default:
        return 0;
    }
}

/// coverage:region atarist/ikbd kind=cases
static void exec(rl_ikbd *k, uint64_t ns, uint8_t c, const uint8_t *a)
{
    switch (c) {
    case 0x80:
        if (a[0] == 0x01) {
            soft_reset(k);
            k->reset_pending = true;
            k->reset_at = ns + RL_IKBD_RESET_NS;
        }
        break;
    case 0x07:
        k->btn_action = a[0];
        break;
    case 0x08:
        k->mouse_mode = RL_IKBD_MOUSE_RELATIVE;
        k->mouse_off = false;
        break;
    case 0x09:
        k->mouse_mode = RL_IKBD_MOUSE_ABSOLUTE;
        k->mouse_off = false;
        k->abs_max[0] = (uint16_t)(a[0] << 8 | a[1]);
        k->abs_max[1] = (uint16_t)(a[2] << 8 | a[3]);
        break;
    case 0x0A:
        k->mouse_mode = RL_IKBD_MOUSE_KEYCODE;
        k->mouse_off = false;
        k->delta[0] = a[0];
        k->delta[1] = a[1];
        break;
    case 0x0B:
        k->th[0] = a[0];
        k->th[1] = a[1];
        break;
    case 0x0C:
        k->scale[0] = a[0];
        k->scale[1] = a[1];
        break;
    case 0x0D:
        report_abs(k);
        break;
    case 0x0E:
        k->abs_pos[0] = (uint16_t)(a[1] << 8 | a[2]);
        k->abs_pos[1] = (uint16_t)(a[3] << 8 | a[4]);
        break;
    case 0x0F:
        k->origin_top = false;
        break;
    case 0x10:
        k->origin_top = true;
        break;
    case 0x11:
        k->paused = false;
        break;
    case 0x12:
        k->mouse_off = true;
        break;
    case 0x13:
        k->paused = true;
        break;
    case 0x14:
        k->joy_mode = RL_IKBD_JOY_EVENT;
        break;
    case 0x15:
        k->joy_mode = RL_IKBD_JOY_INTERROGATE;
        break;
    case 0x16:
        put(k, 0xFD);
        put(k, k->joy[0]);
        put(k, k->joy[1]);
        break;
    case 0x17:
        k->joy_mode = RL_IKBD_JOY_MONITOR;
        k->joy_rate = a[0];
        break;
    case 0x18:
        k->joy_mode = RL_IKBD_JOY_MONITOR;
        break;
    case 0x19:
        k->joy_mode = RL_IKBD_JOY_KEYCODE;
        break;
    case 0x1A:
        k->joy_mode = RL_IKBD_JOY_DISABLED;
        break;
    case 0x1B:
        memcpy(k->tod, a, 6);
        k->tod_at = ns;
        break;
    case 0x1C:
        tod_advance(k, ns);
        put(k, 0xFC);
        for (unsigned i = 0; i < 6; i++)
            put(k, k->tod[i]);
        break;
    case 0x21:
        put(k, 0xF6);
        put(k, 0x20);
        for (unsigned i = 0; i < 6; i++)
            put(k, 0);
        break;
    case 0x87:
        status8(k, 0x07, k->btn_action, 0, 0, 0, 0, 0);
        break;
    case 0x88:
        status8(k, k->mouse_mode == RL_IKBD_MOUSE_RELATIVE ? 0x08u : 0, 0, 0, 0, 0, 0, 0);
        break;
    case 0x89:
        if (k->mouse_mode == RL_IKBD_MOUSE_ABSOLUTE)
            status8(k, 0x09, (uint8_t)(k->abs_max[0] >> 8), (uint8_t)k->abs_max[0], (uint8_t)(k->abs_max[1] >> 8),
                    (uint8_t)k->abs_max[1], 0, 0);
        else
            status8(k, 0, 0, 0, 0, 0, 0, 0);
        break;
    case 0x8A:
        if (k->mouse_mode == RL_IKBD_MOUSE_KEYCODE)
            status8(k, 0x0A, k->delta[0], k->delta[1], 0, 0, 0, 0);
        else
            status8(k, 0, 0, 0, 0, 0, 0, 0);
        break;
    case 0x8B:
        status8(k, 0x0B, k->th[0], k->th[1], 0, 0, 0, 0);
        break;
    case 0x8C:
        status8(k, 0x0C, k->scale[0], k->scale[1], 0, 0, 0, 0);
        break;
    case 0x8F:
        status8(k, k->origin_top ? 0u : 0x0Fu, 0, 0, 0, 0, 0, 0);
        break;
    case 0x90:
        status8(k, k->origin_top ? 0x10u : 0u, 0, 0, 0, 0, 0, 0);
        break;
    case 0x92:
        status8(k, k->mouse_off ? 0x12u : 0u, 0, 0, 0, 0, 0, 0);
        break;
    case 0x94:
        status8(k, k->joy_mode == RL_IKBD_JOY_EVENT ? 0x14u : 0u, 0, 0, 0, 0, 0, 0);
        break;
    case 0x95:
        status8(k, k->joy_mode == RL_IKBD_JOY_INTERROGATE ? 0x15u : 0u, 0, 0, 0, 0, 0, 0);
        break;
    case 0x99:
        status8(k, k->joy_mode == RL_IKBD_JOY_KEYCODE ? 0x19u : 0u, 0, 0, 0, 0, 0, 0);
        break;
    case 0x9A:
        status8(k, k->joy_mode == RL_IKBD_JOY_DISABLED ? 0x1Au : 0u, 0, 0, 0, 0, 0, 0);
        break;
    default:
        break;
    }
}
/// coverage:end

static void feed(rl_ikbd *k, uint64_t ns, uint8_t b)
{
    if (!k->cmd) {
        int n = arg_len(b);
        if (n == 0) {
            exec(k, ns, b, k->args);
            return;
        }
        k->cmd = b;
        k->want = (uint8_t)n;
        k->have = 0;
        return;
    }
    k->args[k->have++] = b;
    if (k->cmd == 0x20 && k->have == 3) {
        unsigned count = k->args[2] > 128u ? 128u : k->args[2];
        k->want = (uint8_t)(3u + count);
    }
    if (k->have >= k->want) {
        uint8_t c = k->cmd;
        k->cmd = 0;
        exec(k, ns, c, k->args);
    }
}

void rl_ikbd_command_byte(rl_ikbd *k, uint64_t ns, uint8_t byte)
{
    if (k->rx_count == RL_IKBD_RX)
        return;
    unsigned i = (k->rx_head + k->rx_count) % RL_IKBD_RX;
    k->rx[i].ready = ns + RL_IKBD_BYTE_NS;
    k->rx[i].byte = byte;
    k->rx_count++;
}

/// coverage: atarist/hardware ikbd.timing
void rl_ikbd_run(rl_ikbd *k, uint64_t ns, rl_acia *kbd)
{
    while (k->rx_count && k->rx[k->rx_head].ready <= ns) {
        uint64_t t = k->rx[k->rx_head].ready;
        uint8_t b = k->rx[k->rx_head].byte;
        k->rx_head = (k->rx_head + 1) % RL_IKBD_RX;
        k->rx_count--;
        feed(k, t, b);
    }
    if (k->reset_pending && ns >= k->reset_at) {
        k->reset_pending = false;
        put(k, 0xF1);
    }
    if (!k->paused && k->count && ns >= k->next_tx) {
        if (rl_acia_rx_byte(kbd, k->fifo[k->head])) {
            k->head = (k->head + 1) % RL_IKBD_FIFO;
            k->count--;
            k->next_tx = ns + RL_IKBD_BYTE_NS;
        } else {
            k->next_tx = ns + RL_IKBD_BYTE_NS / 10u;
        }
    }
}

uint64_t rl_ikbd_next_event(const rl_ikbd *k, uint64_t ns)
{
    uint64_t t = UINT64_MAX;
    if (k->rx_count)
        t = k->rx[k->rx_head].ready;
    if (k->reset_pending && k->reset_at < t)
        t = k->reset_at;
    if (!k->paused && k->count && k->next_tx < t)
        t = k->next_tx;
    if (t <= ns && t != UINT64_MAX)
        t = ns + 1;
    return t;
}

/// coverage: atarist/ikbd input.keys
void rl_ikbd_key(rl_ikbd *k, uint64_t ns, uint8_t scancode, bool down)
{
    (void)ns;
    put(k, (uint8_t)(down ? (scancode & 0x7Fu) : (scancode | 0x80u)));
}

/// coverage: atarist/ikbd input.mouse
void rl_ikbd_mouse_move(rl_ikbd *k, uint64_t ns, int dx, int dy)
{
    (void)ns;
    k->acc[0] += dx;
    k->acc[1] += dy;
    mouse_flush(k);
}

void rl_ikbd_mouse_buttons(rl_ikbd *k, uint64_t ns, uint8_t buttons)
{
    (void)ns;
    uint8_t old = k->buttons;
    uint8_t press = (uint8_t)(buttons & ~old), release = (uint8_t)(old & ~buttons);
    if (!((press | release) & 3u))
        return;
    k->buttons = buttons & 3u;
    k->btn_events = (uint8_t)(k->btn_events | ((press & 1u) ? 0x01u : 0) | ((release & 1u) ? 0x02u : 0) |
                              ((press & 2u) ? 0x04u : 0) | ((release & 2u) ? 0x08u : 0));
    k->btn_changed = true;
    if (!k->mouse_off && k->mouse_mode == RL_IKBD_MOUSE_KEYCODE) {
        if ((press | release) & RL_IKBD_BUTTON_LEFT)
            put(k, (press & RL_IKBD_BUTTON_LEFT) ? 0x74u : 0xF4u);
        if ((press | release) & RL_IKBD_BUTTON_RIGHT)
            put(k, (press & RL_IKBD_BUTTON_RIGHT) ? 0x75u : 0xF5u);
        k->btn_changed = false;
        return;
    }
    mouse_flush(k);
}

/// coverage: atarist/ikbd input.joystick
void rl_ikbd_joystick(rl_ikbd *k, uint64_t ns, unsigned port, uint8_t bits)
{
    (void)ns;
    port &= 1u;
    if (bits == k->joy[port])
        return;
    k->joy[port] = bits;
    if (k->joy_mode == RL_IKBD_JOY_EVENT) {
        put(k, (uint8_t)(0xFEu + port));
        put(k, bits);
    }
}

void rl_ikbd_save(const rl_ikbd *k, rl_stw *w)
{
    stw_bytes(w, k->fifo, sizeof k->fifo);
    stw_u32(w, k->head);
    stw_u32(w, k->count);
    stw_u64(w, k->next_tx);
    for (unsigned i = 0; i < RL_IKBD_RX; i++) {
        stw_u64(w, k->rx[i].ready);
        stw_u8(w, k->rx[i].byte);
    }
    stw_u32(w, k->rx_head);
    stw_u32(w, k->rx_count);
    stw_u8(w, k->reset_pending);
    stw_u64(w, k->reset_at);
    stw_u8(w, k->cmd);
    stw_u8(w, k->have);
    stw_u8(w, k->want);
    stw_bytes(w, k->args, sizeof k->args);
    stw_u8(w, k->mouse_mode);
    stw_u8(w, k->mouse_off);
    stw_u8(w, k->joy_mode);
    stw_u8(w, k->joy_rate);
    stw_u8(w, k->btn_action);
    stw_bytes(w, k->th, 2);
    stw_bytes(w, k->scale, 2);
    stw_bytes(w, k->delta, 2);
    for (unsigned i = 0; i < 2; i++) {
        stw_u16(w, k->abs_max[i]);
        stw_u16(w, k->abs_pos[i]);
        stw_u32(w, (uint32_t)k->acc[i]);
    }
    stw_u8(w, k->origin_top);
    stw_u8(w, k->buttons);
    stw_u8(w, k->btn_events);
    stw_u8(w, k->btn_changed);
    stw_bytes(w, k->joy, 2);
    stw_u8(w, k->paused);
    stw_bytes(w, k->tod, 6);
    stw_u64(w, k->tod_at);
}

bool rl_ikbd_load(rl_ikbd *k, rl_str *r)
{
    str_bytes(r, k->fifo, sizeof k->fifo);
    k->head = str_u32(r) % RL_IKBD_FIFO;
    k->count = str_u32(r);
    k->next_tx = str_u64(r);
    for (unsigned i = 0; i < RL_IKBD_RX; i++) {
        k->rx[i].ready = str_u64(r);
        k->rx[i].byte = str_u8(r);
    }
    k->rx_head = str_u32(r) % RL_IKBD_RX;
    k->rx_count = str_u32(r);
    k->reset_pending = str_u8(r) != 0;
    k->reset_at = str_u64(r);
    k->cmd = str_u8(r);
    k->have = str_u8(r);
    k->want = str_u8(r);
    str_bytes(r, k->args, sizeof k->args);
    k->mouse_mode = str_u8(r);
    k->mouse_off = str_u8(r) != 0;
    k->joy_mode = str_u8(r);
    k->joy_rate = str_u8(r);
    k->btn_action = str_u8(r);
    str_bytes(r, k->th, 2);
    str_bytes(r, k->scale, 2);
    str_bytes(r, k->delta, 2);
    for (unsigned i = 0; i < 2; i++) {
        k->abs_max[i] = str_u16(r);
        k->abs_pos[i] = str_u16(r);
        k->acc[i] = (int32_t)str_u32(r);
    }
    k->origin_top = str_u8(r) != 0;
    k->buttons = str_u8(r);
    k->btn_events = str_u8(r);
    k->btn_changed = str_u8(r) != 0;
    str_bytes(r, k->joy, 2);
    k->paused = str_u8(r) != 0;
    str_bytes(r, k->tod, 6);
    k->tod_at = str_u64(r);
    if (k->count > RL_IKBD_FIFO || k->rx_count > RL_IKBD_RX || k->have > sizeof k->args)
        r->bad = true;
    return !r->bad;
}
