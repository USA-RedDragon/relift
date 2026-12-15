/**
 * @file audio.c
 * @brief GameCube DSP interface, ARAM transfers and audio clocks.
 */
#include "gc_int.h"

#include <string.h>

static uint32_t word(const rl_gc *m, unsigned reg)
{
    const uint8_t *p = m->stored + reg;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put(rl_gc *m, unsigned reg, uint32_t value)
{
    for (unsigned i = 0; i < 4; i++)
        m->stored[reg + i] = (uint8_t)(value >> (24 - i * 8));
}

/* The copy is visible immediately; busy and the interrupt follow the bus
 * (246 CPU cycles per cache line, 12 cycles per TB tick; Dolphin DSP.cpp).
 * The absent expansion port does not alias the 16 MiB internal memory. */
static void ar_dma(rl_gc *m)
{
    uint32_t mem = word(m, 0x5020) & 0x03ffffe0u;
    uint32_t ar = word(m, 0x5024) & 0x03ffffe0u;
    uint32_t count = word(m, 0x5028);
    uint32_t size = count & 0x03ffffe0u;
    bool read = count >> 31;
    bool internal = ar < sizeof m->aram;
    for (uint32_t i = 0; i < size; i += 32) {
        uint32_t addr = (mem + i) & 0x3ffffff;
        uint32_t off = (ar + i) & (sizeof m->aram - 1);
        if (addr >= RL_GC_MEM1_SIZE)
            continue;
        if (read) {
            if (internal)
                memcpy(m->mem1 + addr, m->aram + off, 32);
            else
                memset(m->mem1 + addr, 0, 32);
        } else if (internal) {
            memcpy(m->aram + off, m->mem1 + addr, 32);
            if ((m->stored[0x5013] & 15) == 4 && ar + i < 0x400000)
                memcpy(m->aram + off + 0x400000, m->mem1 + addr, 32);
        }
    }
    put(m, 0x5020, mem + size);
    put(m, 0x5024, ar + size);
    put(m, 0x5028, count & 0x80000000u);
    m->dsp_control |= 0x200;
    m->ar_done = m->now + (size / 32 * 41 + 1) / 2;
}

void rl_gc_dsp_write(rl_gc *m, uint32_t offset, uint16_t v)
{
    switch (offset) {
    case 0x500a:
        /* Three write-one-to-clear flags and read-only ARAM busy. */
        m->dsp_control = (m->dsp_control & (0x200 | (0xa8 & ~v))) | (v & 0x0d56);
        if (v & 1) {
            m->dsp_mail = true;
            m->dsp_mail_value = RL_GC_DSP_BOOT_MAIL;
            m->dsp_mail_at = m->now + RL_GC_DSP_BOOT_DELAY;
        }
        return;
    case 0x5012: v &= 0x7f; break;
    case 0x5016: return;
    case 0x501a: v &= 0x7ff; break;
    case 0x5020:
    case 0x5024: v &= 0x3ff; break;
    case 0x5028: v &= 0x83ff; break;
    case 0x5022:
    case 0x5026:
    case 0x502a: v &= 0xffe0; break;
    }
    m->stored[offset] = (uint8_t)(v >> 8);
    m->stored[offset + 1] = (uint8_t)v;
    if (offset == 0x502a)
        ar_dma(m);
}

void rl_gc_audio_update(rl_gc *m)
{
    if ((m->dsp_control & 0x200) && m->now >= m->ar_done)
        m->dsp_control = (m->dsp_control & ~0x200u) | 0x20;
}

uint64_t rl_gc_audio_next(const rl_gc *m)
{
    return (m->dsp_control & 0x200) ? m->ar_done : UINT64_MAX;
}
