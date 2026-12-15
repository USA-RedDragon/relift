/**
 * @file dsp.c
 * @brief GameCube DSP boot ROM mailbox and task-level HLE.
 */
#include "gc_int.h"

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
    m->dsp_hash = m->dsp_command = m->dsp_len = 0;
    m->dsp_image = m->dsp_pb = m->dsp_output = 0;
    m->dsp_control &= ~0x80u;
    reply(m, RL_GC_DSP_BOOT_MAIL, false);
    m->dsp_mail_at += RL_GC_DSP_BOOT_DELAY;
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
        if (hash == AESND_2023 || hash == AESND_2022_PAD) {
            m->dsp_hash = hash;
            reply(m, 0xdcd10000, true);
        }
        break;
    }
    /* B002 (DMEM size) and C002 (IRAM destination) need no transfer in HLE. */
    }
}

void rl_gc_dsp_mail(rl_gc *m, uint32_t value)
{
    if (!m->dsp_hash)
        boot(m, value);
    else if (value == 0xcdd10002)
        rl_gc_dsp_reset(m);
}
