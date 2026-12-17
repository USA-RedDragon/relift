/**
 * @file dsp.c
 * @brief GameCube DSP boot ROM mailbox and task-level HLE.
 */
#include "gc_int.h"
#include "core.h"

#include <string.h>

#define AESND_2023 0x002e5e41u
#define AESND_2022_PAD 0x2e5e4100u

static void reply(rl_gc *m, uint32_t mail, bool irq)
{
    m->dsp_mail_value = mail;
    m->dsp_mail_at = m->now;
    m->dsp_mail = true;
    if (irq)
        m->dsp_control |= 0x80;
}

void rl_gc_dsp_reset(rl_gc *m)
{
    memset(&m->zelda, 0, sizeof m->zelda);
    memset(&m->wii_ax, 0, sizeof m->wii_ax);
    m->dsp_hash = m->dsp_command = m->dsp_len = 0;
    m->ax_irq = m->ax_words = m->ax_release = 0;
    m->ax_yield = false;
    m->dsp_image = m->dsp_pb = m->dsp_output = 0;
    m->dsp_control &= ~0x80u;
    reply(m, RL_GC_DSP_BOOT_MAIL, false);
    m->dsp_mail_at += rl_gc_ticks(m, RL_GC_DSP_BOOT_DELAY);
}

/* The boot ROM takes command/value pairs. Identify the uploaded instruction
 * image in MEM1, not the program's title or an address in the executable.
 * Use the Ector fingerprint so the ucode IDs are comparable with Dolphin. */
static void boot(rl_gc *m, uint32_t mail)
{
    uint16_t command = m->dsp_command;
    m->dsp_command = 0;
    switch (command) {
    case 0:
        if (mail >> 16 == 0x80f3)
            m->dsp_command = (uint16_t)mail;
        else
            reply(m, 0xfeee0000 | (mail & 0xffff), false);
        break;
    case 0xa001: m->dsp_image = mail; break;
    case 0xa002: m->dsp_len = (uint16_t)mail; break;
    case 0xd001: {
        int64_t addr = rl_gc_mem1_offset(m->dsp_image, m->dsp_len);
        if (addr < 0 || !m->dsp_len)
            return;
        uint32_t hash = 0;
        for (unsigned i = 0; i < m->dsp_len; i++) {
            hash ^= m->mem1[addr + i];
            hash = hash << 3 | hash >> 29;
        }
        if (rl_gc_zelda_boot(m, hash))
            return;
        switch (hash) {
        case AESND_2023:
        case AESND_2022_PAD:
        case 0x3ad3b7ac:
        case 0x3daf59b9:
        case 0x4e8a8b21:
        case 0x07f88145:
        case 0xe2136399:
        case 0x3389a79e:
        case 0xfa450138:
        case 0x7699af32:
        case 0xd9c4bf34:
        case 0xadbc06bd:
        case 0x347112ba:
        case 0x4cc52064:
            break;
        default:
            /* Like Dolphin GC HLE, try the AX protocol for an unknown image.
             * Do not mix anything until a BABE list has actually arrived. */
            rl_log(RL_LOG_WARN, "gc-dsp", "unknown ucode %08x; trying AX mail protocol", hash);
            break;
        }
        m->dsp_hash = hash;
        reply(m, 0xdcd10000, true);
        break;
    }
    /* B002 (DMEM size) and C002 (IRAM destination) need no transfer in HLE. */
    }
}

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }
static void set16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void set32(uint8_t *p, uint32_t v)
{
    set16(p, (uint16_t)(v >> 16));
    set16(p + 2, (uint16_t)v);
}

static int16_t clip(int x) { return x > 32767 ? 32767 : x < -32768 ? -32768 : (int16_t)x; }

/* libogc AESnd's 64-byte PB uses sample addresses (not byte addresses)
 * and an inclusive loop end. Each frame consumes the previously latched
 * sample, then advances by the integer part of the 16.16 phase. */
static void aesnd_mix(rl_gc *m, uint8_t *pb)
{
    uint32_t flags = get32(pb + 40), start = get32(pb + 4), end = get32(pb + 8);
    set32(pb + 40, flags | 0x100000);
    m->dsp_output = get32(pb);
    if ((flags & 0x40000008) != 0x40000000 || !start || start > end)
        return;
    uint32_t cursor = get32(pb + 12), step = get32(pb + 22), delay = get32(pb + 36);
    uint16_t phase = get16(pb + 26);
    int16_t sample[2] = {(int16_t)get16(pb + 28), (int16_t)get16(pb + 30)};
    unsigned channels = 1 + (flags & 1);
    unsigned skip = delay < 96 ? delay : 96;
    set32(pb + 36, delay - skip);
    for (unsigned i = skip; i < 96; i++) {
        for (unsigned ch = 0; ch < 2; ch++)
            m->dsp_mix[i][ch] = clip(m->dsp_mix[i][ch] + sample[ch]);
        uint32_t advance = step + phase;
        phase = (uint16_t)advance;
        for (unsigned n = advance >> 16; n; n--) {
            for (unsigned ch = 0; ch < channels; ch++) {
                uint16_t raw = (flags & 2) ? get16(m->aram + ((cursor * 2) & 0xfffffe))
                                           : (uint16_t)(m->aram[cursor & 0xffffff] << 8);
                cursor = cursor == end ? start : cursor + 1;
                set16(pb + 18, get16(pb + 16));
                set16(pb + 16, raw);
                sample[ch] = (int16_t)(raw ^ ((flags & 4) ? 0x8000 : 0));
            }
            if (channels == 1)
                sample[1] = sample[0];
            for (unsigned ch = 0; ch < 2; ch++)
                sample[ch] = clip((sample[ch] * get16(pb + 32 + ch * 2)) >> 8);
        }
    }
    set32(pb + 12, cursor);
    set16(pb + 26, phase);
    set16(pb + 28, (uint16_t)sample[0]);
    set16(pb + 30, (uint16_t)sample[1]);
}

static void aesnd(rl_gc *m, uint32_t mail)
{
    if (m->dsp_command == 0x80) {
        m->dsp_pb = mail;
        m->dsp_command = 0;
        return;
    }
    switch (mail) {
    case 0xface0080:
        m->dsp_command = 0x80;
        return;
    case 0xface0010:
    case 0xface0020: {
        int64_t at = rl_gc_mem1_offset(m->dsp_pb, 64);
        if (at < 0)
            return;
        if (mail == 0xface0010)
            memset(m->dsp_mix, 0, sizeof m->dsp_mix);
        aesnd_mix(m, m->mem1 + at);
        break;
    }
    case 0xface0100: {
        int64_t at = rl_gc_mem1_offset(m->dsp_output, sizeof m->dsp_mix);
        if (at < 0)
            return;
        for (unsigned i = 0; i < 96; i++) {
            set16(m->mem1 + at + i * 4, (uint16_t)m->dsp_mix[i][1]);
            set16(m->mem1 + at + i * 4 + 2, (uint16_t)m->dsp_mix[i][0]);
        }
        break;
    }
    case 0xfacedead:
        reply(m, 0xdcd10003, true);
        return;
    default: return;
    }
    reply(m, 0xdcd10004, true);
}

/* Output SYNC mails precede the task YIELD. Reading the low half consumes
 * one mail; never overwrite an unread SYNC with a later one. */
void rl_gc_dsp_next(rl_gc *m)
{
    rl_wii_ax *ax = &m->wii_ax;
    if (!ax->pending_yield) {
        if (ax->pending_resume) {
            ax->pending_resume = false;
            reply(m, 0xdcd10001, true);
        }
        return;
    }
    if (ax->syncs && --ax->syncs) {
        reply(m, 0xdcd10004, true);
        return;
    }
    ax->pending_yield = false;
    bool due = m->now >= ax->yield_at;
    reply(m, 0xdcd10002, due);
    /* Visibility is immediate; only an initially empty queue delays IRQ. */
    m->dsp_mail_at = m->now;
    m->ax_irq = due ? 0 : ax->yield_at;
}

void rl_gc_dsp_mail(rl_gc *m, uint32_t value)
{
    if (!m->dsp_hash)
        boot(m, value);
    else if (rl_gc_zelda_mail(m, value))
        return;
    else if (value == 0xcdd10002)
        rl_gc_dsp_reset(m);
    else if (m->dsp_hash == AESND_2023 || m->dsp_hash == AESND_2022_PAD)
        aesnd(m, value);
    else if (m->ax_yield) {
        if (value == 0xcdd10000) {
            if (rl_wii_ax_known(m->dsp_hash) && (m->wii_ax.pending_yield || m->dsp_mail))
                m->wii_ax.pending_resume = true;
            else
                reply(m, 0xdcd10001, true);
        }
        m->ax_yield = false;
    } else if (m->ax_words) {
        if (rl_wii_ax_known(m->dsp_hash)) {
            rl_wii_ax *ax = &m->wii_ax;
            ax->syncs = 0;
            if (rl_wii_ax_list(m, ax, value, m->ax_words)) {
                ax->pending_yield = true;
                ax->yield_at = m->now + (ax->syncs ? 0 : 209);
                m->ax_yield = true;
                if (ax->syncs)
                    reply(m, 0xdcd10004, true);
                else
                    rl_gc_dsp_next(m);
            } else {
                rl_log(RL_LOG_ERROR, "gc-dsp", "invalid or unsupported Wii AX list at %08x (%u words)", value, m->ax_words);
            }
        } else if (rl_gc_ax_list(m, value, m->ax_words)) {
            /* HLE timing: Dolphin delays YIELD by 2500 CPU cycles. */
            reply(m, 0xdcd10002, false);
            m->dsp_mail_at = m->ax_irq = m->now + 209;
            m->ax_yield = true;
        }
        m->ax_words = 0;
    } else if (value >> 16 == 0xbabe) {
        m->ax_words = (uint16_t)value;
    }
}