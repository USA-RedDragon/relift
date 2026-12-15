/**
 * @file zelda_mail.c
 * @brief Zelda task protocols: direct command words or counted lists.
 */
#include "gc_int.h"

#include <string.h>

enum protocol { OTHER, LIGHT, GROUPS, WHOLE };

static enum protocol protocol(uint32_t hash)
{
    switch (hash) {
    case 0x42f64ac4:
    case 0x4be6a5cb:
    case 0xdf059f68:
    case 0x24b22038:
    case 0x6ba3b3ea: return LIGHT;
    case 0x267fd05a:
    case 0x56d36052: return WHOLE;
    case 0x86840740:
    case 0x2fcdf1ec:
    case 0x6ca33a6d: return GROUPS;
    default: return OTHER;
    }
}

static void send(rl_gc *m, uint32_t value, bool irq)
{
    rl_gc_zelda *z = &m->zelda;
    if (m->dsp_mail) {
        if (z->count < sizeof z->replies / sizeof *z->replies) {
            z->replies[z->count++] = value;
            z->notify |= irq;
        }
        return;
    }
    m->dsp_mail_value = value;
    m->dsp_mail = true;
    m->dsp_mail_at = m->now;
    if (irq)
        m->dsp_control |= 0x80;
}

void rl_gc_zelda_next(rl_gc *m)
{
    rl_gc_zelda *z = &m->zelda;
    send(m, z->replies[0], z->notify);
    z->notify = false;
    z->count--;
    memmove(z->replies, z->replies + 1, z->count * sizeof *z->replies);
}

bool rl_gc_zelda_boot(rl_gc *m, uint32_t hash)
{
    enum protocol kind = protocol(hash);
    if (kind == OTHER)
        return false;
    m->dsp_hash = hash;
    m->dsp_mail = false;
    memset(&m->zelda, 0, sizeof m->zelda);
    if (kind == LIGHT) {
        send(m, 0x88881111, false);
    } else {
        send(m, 0xdcd10000, true);
        send(m, 0xf3551111, false);
    }
    return true;
}

static void ack(rl_gc *m, unsigned sync)
{
    send(m, 0xdcd10004, true);
    send(m, 0xf3550000 | sync, false);
}

static void render(rl_gc *m, unsigned limit)
{
    rl_gc_zelda *z = &m->zelda;
    if (z->frames && rl_gc_zelda_render(m, limit)) {
        ack(m, 0xff00 | z->frame++);
        if (!--z->frames) {
            send(m, 0xdcd10005, true);
            z->blocked = true;
        }
    }
}

static unsigned length(uint32_t hash, unsigned op)
{
    switch (op) {
    case 1: return 5;
    case 2: return hash == 0x6ca33a6d ? 5 : 3;
    case 12:
        if (hash == 0x42f64ac4 || hash == 0x24b22038)
            return 3;
        return hash == 0x4be6a5cb || hash == 0xdf059f68 ? 2 : 1;
    case 13: return protocol(hash) == GROUPS ? 2 : 1;
    default: return 1;
    }
}

static void execute(rl_gc *m, bool light)
{
    rl_gc_zelda *z = &m->zelda;
    while (z->used && !z->frames && !z->blocked && !z->halted) {
        uint32_t first = z->cmd[0];
        unsigned op = (first >> 24) & 127, n = length(m->dsp_hash, op);
        if (n > z->used || !(first >> 31) || (op >= 4 && op <= 9) || op > 15) {
            z->halted = true;
            return;
        }
        rl_gc_zelda_command(m, z->cmd);
        z->used -= (uint8_t)n;
        memmove(z->cmd, z->cmd + n, z->used * sizeof *z->cmd);
        if (op == 2) {
            z->frames = (uint8_t)(first >> 16);
            z->frame = 0;
            if (!light && z->voices)
                render(m, 0);
        }
        if (light) {
            if (op != 3)
                send(m, 0x80000062u + (op == 2 ? 0 : 2 * op), false);
        } else if (op != 2) {
            ack(m, first >> 16);
        }
    }
}

bool rl_gc_zelda_mail(rl_gc *m, uint32_t value)
{
    rl_gc_zelda *z = &m->zelda;
    enum protocol kind = protocol(m->dsp_hash);
    if (kind == OTHER)
        return false;
    if (z->halted)
        return true;
    if (z->words) {
        z->cmd[z->used++] = value;
        if (!--z->words)
            execute(m, kind == LIGHT);
    } else if (kind == LIGHT) {
        if (z->frames) {
            if (!value) {
                memset(z->masks, 0xff, sizeof z->masks);
                rl_gc_zelda_render(m, 256);
                z->frames--;
                m->dsp_control |= 0x80;
            }
        } else if (value >> 31) {
            z->cmd[0] = value;
            z->used = 1;
            z->words = (uint8_t)(length(m->dsp_hash, (value >> 24) & 127) - 1);
            if (!z->words)
                execute(m, true);
        }
    } else if (z->groups) {
        if (kind == WHOLE) {
            unsigned at = z->groups == 2 ? 0 : 2;
            z->masks[at] = (uint16_t)(value >> 16);
            z->masks[at + 1] = (uint16_t)value;
            if (!--z->groups)
                render(m, 256);
        } else {
            unsigned group = (value >> 16) & 15;
            z->masks[group] = (uint16_t)value;
            z->groups = 0;
            render(m, (group + 1) * 16);
        }
    } else if (value >> 31) {
        switch ((uint16_t)value) {
        case 2: rl_gc_dsp_reset(m); break;
        case 3:
            z->blocked = false;
            execute(m, false);
            break;
        default: z->halted = true; break;
        }
    } else if (!(uint16_t)value) {
        if (z->frames)
            z->groups = kind == WHOLE ? 2 : 1;
        else
            z->halted = true;
    } else if ((uint16_t)value <= sizeof z->cmd / sizeof *z->cmd - z->used) {
        z->words = (uint8_t)value;
    } else {
        z->halted = true;
    }
    return true;
}
