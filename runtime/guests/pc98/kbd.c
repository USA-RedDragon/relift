#include "kbd.h"

#include <string.h>

enum {
    ST_TXRDY = 0x01,
    ST_RXRDY = 0x02,
    ST_TXEMPTY = 0x04,
    ST_ERR = 0x38,
    ST_DSR = 0x80,
    CMD_TXEN = 0x01,
    CMD_SBRK = 0x08,
    CMD_ER = 0x10,
    CMD_IR = 0x40
};

static void irq(rl_pc98_kbd *k, bool level, uint64_t ns)
{
    if (k->bus.irq)
        k->bus.irq(k->bus.user, level, ns);
}

void rl_pc98_kbd_reset(rl_pc98_kbd *k, const rl_pc98_kbd_bus *bus)
{
    memset(k, 0, sizeof *k);
    k->mode = 0x5E;
    k->data = 0xFF;
    k->expect_mode = true;
    if (bus)
        k->bus = *bus;
}

static void enqueue(rl_pc98_kbd *k, uint8_t code, uint64_t ns)
{
    if (k->count >= RL_PC98_KBD_QUEUE)
        return;
    k->queue[(k->head + k->count) % RL_PC98_KBD_QUEUE] = code;
    k->count++;
    if (!k->rx_ready && !k->transmitting) {
        k->transmitting = true;
        k->arrive_ns = ns + RL_PC98_KBD_FRAME_NS;
    }
}

void rl_pc98_kbd_key(rl_pc98_kbd *k, uint8_t code, bool down, uint64_t ns)
{
    rl_pc98_kbd_run(k, ns);
    uint8_t key = code & 0x7F;
    uint8_t bit = (uint8_t)(1u << (key & 7));
    if (down)
        k->held[key >> 3] |= bit;
    else
        k->held[key >> 3] = (uint8_t)(k->held[key >> 3] & ~bit);
    enqueue(k, (uint8_t)(key | (down ? 0 : 0x80)), ns);
}

void rl_pc98_kbd_run(rl_pc98_kbd *k, uint64_t ns)
{
    if (!k->transmitting || k->rx_ready || k->count == 0 || ns < k->arrive_ns)
        return;
    k->data = k->queue[k->head];
    k->head = (k->head + 1) % RL_PC98_KBD_QUEUE;
    k->count--;
    k->rx_ready = true;
    k->transmitting = false;
    irq(k, true, k->arrive_ns);
}

uint64_t rl_pc98_kbd_next_event(const rl_pc98_kbd *k)
{
    return (k->transmitting && !k->rx_ready && k->count) ? k->arrive_ns : UINT64_MAX;
}

bool rl_pc98_kbd_read(rl_pc98_kbd *k, uint16_t port, uint64_t ns, uint8_t *value)
{
    if (port != 0x41 && port != 0x43)
        return false;
    rl_pc98_kbd_run(k, ns);
    if (port == 0x43) {
        *value = (uint8_t)(k->status | ST_TXRDY | ST_TXEMPTY | ST_DSR | (k->rx_ready ? ST_RXRDY : 0));
        return true;
    }
    *value = k->data;
    if (k->rx_ready) {
        k->rx_ready = false;
        irq(k, false, ns);
        if (k->count) {
            k->transmitting = true;
            k->arrive_ns = ns + RL_PC98_KBD_FRAME_NS;
        }
    }
    return true;
}

bool rl_pc98_kbd_write(rl_pc98_kbd *k, uint16_t port, uint8_t v, uint64_t ns)
{
    if (port == 0x41) {
        if (k->command & CMD_TXEN)
            k->last_tx = v;
        else
            k->mode = v;
        return true;
    }
    if (port != 0x43)
        return false;
    rl_pc98_kbd_run(k, ns);
    if (k->expect_mode) {
        k->mode = v;
        k->expect_mode = false;
        return true;
    }
    uint8_t prev = k->command;
    k->command = v;
    if (v & CMD_IR)
        k->expect_mode = true;
    if (v & CMD_ER)
        k->status = (uint8_t)(k->status & ~ST_ERR);
    if ((prev & CMD_SBRK) && !(v & CMD_SBRK)) {
        k->command = 0;
        k->status = 0;
        bool was = k->rx_ready;
        k->rx_ready = false;
        k->transmitting = false;
        k->count = 0;
        k->head = 0;
        if (was)
            irq(k, false, ns);
        for (unsigned code = 0; code < 0x80; code++)
            if (k->held[code >> 3] & (1u << (code & 7)))
                enqueue(k, (uint8_t)code, ns);
    }
    return true;
}
