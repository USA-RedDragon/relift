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
    memset(&m->dsp_suspended_ax, 0, sizeof m->dsp_suspended_ax);
    memset(m->dsp_upload, 0, sizeof m->dsp_upload);
    m->dsp_suspended_hash = m->dsp_upload_step = 0;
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

/* Callers must check space before appending: the MMIO front is separate
 * from the ring of replies waiting behind it. */
static void wii_ax_reply(rl_gc *m, uint32_t mail, bool irq)
{
    rl_wii_ax *ax = &m->wii_ax;
    if (!m->dsp_mail) {
        reply(m, mail, irq);
        return;
    }
    ax->mail[(ax->mail_head + ax->mail_count) % RL_WII_AX_MAIL_CAPACITY] = mail;
    ++ax->mail_count;
}

void rl_gc_dsp_next(rl_gc *m)
{
    rl_wii_ax *ax = &m->wii_ax;
    uint32_t mail = ax->mail[ax->mail_head];
    ax->mail_head = (ax->mail_head + 1) % RL_WII_AX_MAIL_CAPACITY;
    --ax->mail_count;
    /* HLE policy: every promoted front raises IRQ immediately. */
    reply(m, mail, true);
    if (ax->resume_waiting_for_slot) {
        ax->resume_waiting_for_slot = false;
        wii_ax_reply(m, 0xdcd10001, true);
    }
}

/* The ten-word handoff descriptor carries DRAM download, IRAM upload and
 * DRAM upload triples, with the IRAM entry word between the last two. HLE
 * switches supported AX profiles by image fingerprint; DSP-private DRAM
 * transfers have no equivalent here and are rejected without changing tasks. */
static void wii_ax_upload(rl_gc *m, uint32_t value)
{
    m->dsp_upload[m->dsp_upload_step++ - 1] = value;
    if (m->dsp_upload_step != 11)
        return;
    m->dsp_upload_step = 0;
    unsigned bytes = (uint16_t)m->dsp_upload[4];
    const uint8_t *image = rl_gc_ram(m, m->dsp_upload[3], bytes);
    if (!bytes || bytes > 0x2000 || !image || (uint16_t)m->dsp_upload[1] ||
        (uint16_t)m->dsp_upload[8]) {
        rl_log(RL_LOG_ERROR, "gc-dsp", "unsupported AX task transfer; retaining the active task");
        return;
    }
    uint32_t hash = 0;
    for (unsigned i = 0; i < bytes; i++) {
        hash ^= image[i];
        hash = hash << 3 | hash >> 29;
    }
    if (!rl_wii_ax_known(hash)) {
        rl_log(RL_LOG_ERROR, "gc-dsp", "unsupported AX replacement ucode %08x; retaining the active task", hash);
        return;
    }
    /* Swapping retires the old task's pending mail and delayed IRQs. Its
     * mixer state, unlike transport state, survives suspension. */
    rl_wii_ax *ax = &m->wii_ax;
    ax->mail_head = ax->mail_count = 0;
    ax->resume_waiting_for_slot = false;
    memset(ax->yield_irqs, 0, sizeof ax->yield_irqs);
    bool resume = hash == m->dsp_suspended_hash;
    if (resume) {
        *ax = m->dsp_suspended_ax;
        m->dsp_suspended_hash = 0;
        memset(&m->dsp_suspended_ax, 0, sizeof m->dsp_suspended_ax);
    } else {
        if (!m->dsp_suspended_hash) {
            m->dsp_suspended_hash = m->dsp_hash;
            m->dsp_suspended_ax = *ax;
        }
        memset(ax, 0, sizeof *ax);
    }
    m->dsp_hash = hash;
    m->ax_irq = m->ax_words = 0;
    m->ax_yield = false;
    m->dsp_control &= ~0x80u;
    reply(m, resume ? 0xdcd10001 : 0xdcd10000, true);
}

void rl_gc_dsp_mail(rl_gc *m, uint32_t value)
{
    /* Upload fields are data, even when their bits resemble mailbox commands. */
    if (m->dsp_upload_step) {
        wii_ax_upload(m, value);
        return;
    }
    if (m->ax_yield && rl_wii_ax_known(m->dsp_hash)) {
        /* AX task dispatch uses the low command word, not the CDD1 prefix. */
        if ((uint16_t)value > 3) {
            rl_log(RL_LOG_WARN, "gc-dsp", "unknown AX task mail %08x; still waiting for a task", value);
            return;
        }
        value = 0xcdd10000u | (uint16_t)value;
    }
    if (!m->dsp_hash)
        boot(m, value);
    else if (rl_gc_zelda_mail(m, value))
        return;
    else if (value == 0xcdd10002)
        rl_gc_dsp_reset(m);
    else if (m->dsp_hash == AESND_2023 || m->dsp_hash == AESND_2022_PAD)
        aesnd(m, value);
    else if (m->ax_yield) {
        if (value == 0xcdd10001 && rl_wii_ax_known(m->dsp_hash)) {
            m->dsp_upload_step = 1;
            return;
        }
        if (value == 0xcdd10000) {
            if (rl_wii_ax_known(m->dsp_hash)) {
                /* A list can use the last slot for YIELD. Accept one RESUME
                 * in that case and put it at the tail on the very next pop. */
                if (m->wii_ax.mail_count == RL_WII_AX_MAIL_CAPACITY)
                    m->wii_ax.resume_waiting_for_slot = true;
                else
                    wii_ax_reply(m, 0xdcd10001, true);
            } else {
                reply(m, 0xdcd10001, true);
            }
        }
        m->ax_yield = false;
    } else if (m->ax_words) {
        if (rl_wii_ax_known(m->dsp_hash)) {
            rl_wii_ax *ax = &m->wii_ax;
            unsigned start_syncs = ax->syncs;
            if (rl_wii_ax_list(m, ax, value, m->ax_words)) {
                for (unsigned syncs = ax->syncs - start_syncs; syncs; --syncs)
                    wii_ax_reply(m, 0xdcd10004, true);
                /* A YIELD posted as the only mail is visible immediately,
                 * but its interrupt is delayed by 2500 CPU cycles. */
                if (!m->dsp_mail) {
                    uint64_t due = m->now + RL_WII_AX_YIELD_DELAY;
                    unsigned slot = (uint8_t)due;
                    ax->yield_irqs[slot / 64] |= UINT64_C(1) << (slot % 64);
                    if (!m->ax_irq)
                        m->ax_irq = due;
                }
                wii_ax_reply(m, 0xdcd10002, false);
                m->ax_yield = true;
            } else {
                rl_log(RL_LOG_ERROR, "gc-dsp", "rejected Wii AX list at %08x (%u words)", value, m->ax_words);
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