/** @file hollywood.c
 * @brief Broadway-facing Hollywood register file (WiiBrew hardware registers).
 */
#include "gc_int.h"
#include "core.h"
#include <relift/settings.h>

#define IPC_IRQ 0x40000000u
#define GPIO_OWNER 0xc3a0u

enum { MSG, CTRL, REPLY, ARM, TIMER, ALARM, FLAGS = 12, MASK };

void rl_gc_ipc_bind(rl_gc *m, void *user, void (*request)(void *, uint32_t), void (*poll)(void *))
{
    m->hw.user = user;
    m->hw.request = request;
    m->hw.poll = poll;
    m->hw.trace = user && rl_setting_bool("debug.ios_trace");
}

void rl_gc_ipc_bind_next(rl_gc *m, void *user, uint64_t (*next)(void *))
{
    m->hw.next = next;
    m->hw.next_user = user;
}

uint64_t rl_gc_hw_next(const rl_gc *m)
{
    return m->model == RL_GC_WII && m->hw.next ? m->hw.next(m->hw.next_user) : UINT64_MAX;
}

static void latch(rl_gc *m, uint32_t events)
{
    uint32_t ctrl = m->hw.reg[CTRL];
    if (((events & 2) && (ctrl & 32)) || ((events & 4) && (ctrl & 16)))
        m->hw.reg[FLAGS] |= IPC_IRQ;
}

static bool ready(const rl_gc *m)
{
    return m->model == RL_GC_WII && !(m->hw.reg[CTRL] & 6) && !(m->hw.reg[FLAGS] & IPC_IRQ);
}

bool rl_gc_ipc_ack(rl_gc *m)
{
    if (!ready(m))
        return false;
    m->hw.reg[CTRL] |= 2;
    latch(m, 2);
    return true;
}

bool rl_gc_ipc_reply(rl_gc *m, uint32_t physical)
{
    uint32_t *r = m->hw.reg;
    if (!ready(m)) {
        /* The 1st, 1000th and 1000000th refusal of a held reply: what the game has not yet taken. */
        static unsigned refused;
        static uint32_t last;
        refused = physical == last ? refused + 1 : 1;
        last = physical;
        if (m->hw.trace && (refused == 1 || refused == 1000 || refused == 1000000))
            rl_log(RL_LOG_INFO, "wii-ios",
                   "ipc reply %08x waits (%u tries): ctrl %#x, flags %#x, mask %#x, pi mask %#x, pi pending %s", physical,
                   refused, r[CTRL], r[FLAGS], r[MASK], m->intmr, rl_gc_external(m) ? "yes" : "no");
        return false;
    }
    r[REPLY] = physical;
    r[CTRL] |= 4;
    latch(m, 4);
    if (m->hw.trace)
        rl_log(RL_LOG_INFO, "wii-ios", "ipc reply %08x %s, ctrl %#x, flags %#x, mask %#x, pi mask %#x%s", physical,
               r[FLAGS] & IPC_IRQ ? "raised" : "not raised (IY2 off)", r[CTRL], r[FLAGS], r[MASK], m->intmr,
               r[FLAGS] & IPC_IRQ && (!(r[MASK] & IPC_IRQ) || !(m->intmr & RL_GC_PI_IPC)) ? " (masked)" : "");
    return true;
}

static uint64_t timer(uint64_t ticks) { return ticks / 32; }

void rl_gc_hw_update(rl_gc *m, uint64_t before)
{
    uint32_t start = (uint32_t)timer(before) + m->hw.timer_bias;
    uint32_t distance = m->hw.reg[ALARM] - start;
    if (m->hw.armed && m->now >= before && timer(m->now) - timer(before) >= (distance ? distance : 1ull << 32)) {
        m->hw.reg[FLAGS] |= 1;
        m->hw.armed = false;
    }
    if (m->hw.poll)
        m->hw.poll(m->hw.user);
}

uint32_t rl_gc_hw_read(rl_gc *m, uint32_t offset)
{
    uint32_t *r = m->hw.reg;
    switch (offset) {
    case 0x10: return (uint32_t)timer(m->now) + m->hw.timer_bias;
    case 0x64: return UINT32_MAX;
    case 0xc0: case 0xc4: case 0xc8: return r[(offset + 32) / 4] & GPIO_OWNER;
    case 0xfc: return GPIO_OWNER;
    default: return r[offset / 4];
    }
}

void rl_gc_hw_write(rl_gc *m, uint32_t offset, uint32_t value)
{
    uint32_t *r = m->hw.reg;
    switch (offset) {
    case 0x04:
        if (m->hw.trace && (value & r[CTRL] & 6))
            rl_log(RL_LOG_INFO, "wii-ios", "ipc ctrl write %#x acknowledges the %s", value,
                   (value & r[CTRL] & 6) == 6 ? "ack and reply" : value & r[CTRL] & 4 ? "reply" : "ack");
        else if (m->hw.trace)
            rl_log(RL_LOG_INFO, "wii-ios", "ipc ctrl write %#x (ctrl %#x, flags %#x, mask %#x)", value, r[CTRL],
                   r[FLAGS], r[MASK]);
        r[CTRL] = (r[CTRL] & 6 & ~value) | (value & 0x38);
        if (value & 1) {
            r[CTRL] |= 2;
            if (m->hw.request)
                m->hw.request(m->hw.user, r[MSG]);
        }
        latch(m, r[CTRL] | value);
        break;
    case 0x08: case 0xc8: case 0xe8: case 0xfc: return;
    case 0x10: m->hw.timer_bias = value - (uint32_t)timer(m->now); return;
    case 0x14: m->hw.armed = true; r[ALARM] = value; return;
    case 0x30:
        if (m->hw.trace && (value & r[FLAGS] & IPC_IRQ))
            rl_log(RL_LOG_INFO, "wii-ios", "ipc flags write %#x clears the interrupt", value);
        r[FLAGS] &= ~value;
        latch(m, r[CTRL]);
        break;
    case 0xc0: case 0xc4:
        r[(offset + 32) / 4] = (r[(offset + 32) / 4] & ~GPIO_OWNER) | (value & GPIO_OWNER);
        return;
    default: r[offset / 4] = value; return;
    }
    if (m->hw.poll && !(r[CTRL] & 6) && !(r[FLAGS] & IPC_IRQ))
        m->hw.poll(m->hw.user);
}
