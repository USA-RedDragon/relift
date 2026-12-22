/**
 * @file audio.c
 * @brief GameCube DSP interface, ARAM transfers and audio clocks.
 */
#include "gc_int.h"
#include "relift/audio.h"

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

/* 108 MHz / 2248 or / 3372. One block is exactly 6744 or 10116 TB ticks;
 * the same numbers count eighth-ticks per individual streaming sample. */
static unsigned aid_period(const rl_gc *m) { return (unsigned)rl_gc_ticks(m, (m->stored[0x6c03] & 64) ? 10116 : 6744); }
static unsigned ais_period(const rl_gc *m) { return (unsigned)rl_gc_ticks(m, (m->stored[0x6c03] & 2) ? 6744 : 10116); }

void rl_gc_ai_write(rl_gc *m, uint32_t offset, uint32_t value)
{
    if (offset == 0x6c00) {
        unsigned old = m->stored[0x6c03];
        if ((value & 32) || ((old ^ value) & 3))
            m->ais_phase = m->now * 8;
        if (value & 32)
            put(m, 0x6c08, 0);
        value = (value & 0x57) | (old & ~value & 8);
        put(m, offset, value);
        if ((old ^ value) & 64)
            m->aid_next = m->now + aid_period(m);
    } else {
        if (offset == 0x6c08)
            m->ais_phase = m->now * 8;
        put(m, offset, value);
    }
}

static void aid_reload(rl_gc *m)
{
    m->aid_addr = word(m, 0x5030) & (m->model == RL_GC_WII ? 0x1fffffe0 : 0x03ffffe0);
    m->aid_left = word(m, 0x5034) & 0x7fff;
    put(m, 0x5038, m->aid_left ? m->aid_left - 1 : 0);
}

static void aid_block(rl_gc *m)
{
    unsigned rate = (m->stored[0x6c03] & 64) ? 32028 : 48042;
    if (rate != m->aid_rate) {
        rl_audio_close(m->audio);
        m->audio = rl_audio_open(rate, 2);
        m->aid_rate = rate;
        rl_audio_pause(m->audio, false);
    }
    int16_t pcm[16] = {0};
    if (!(m->stored[0x5036] & 0x80)) {
        rl_audio_write(m->audio, pcm, 8);
        return;
    }
    const uint8_t *ram = rl_gc_ram(m, m->aid_addr, 32);
    if (ram) {
        /* MEM1 has big-endian right then left; the host takes left then right. */
        for (unsigned i = 0; i < 16; i++) {
            const uint8_t *p = ram + 2 * (i ^ 1);
            pcm[i] = (int16_t)(p[0] << 8 | p[1]);
        }
    }
    rl_audio_write(m->audio, pcm, 8);
    m->aid_addr += 32;
    if (m->aid_left && --m->aid_left) {
        put(m, 0x5038, m->aid_left - 1);
    } else {
        aid_reload(m);
        m->dsp_control |= 8;
    }
}

void rl_gc_dsp_write(rl_gc *m, uint32_t offset, uint16_t v)
{
    switch (offset) {
    case 0x500a:
        /* Three write-one-to-clear flags and read-only ARAM busy. */
        m->dsp_control = (m->dsp_control & (0x200 | (0xa8 & ~v))) | (v & 0x0d56);
        if (v & 1) {
            rl_gc_dsp_write(m, 0x5036, 0);
            rl_gc_dsp_reset(m);
        }
        return;
    case 0x5012: v &= 0x7f; break;
    case 0x5016: return;
    case 0x501a: v &= 0x7ff; break;
    case 0x503a: return;
    case 0x5030: v &= m->model == RL_GC_WII ? 0x1fff : 0x03ff; break;
    case 0x5020:
    case 0x5024: v &= 0x3ff; break;
    case 0x5028: v &= 0x83ff; break;
    case 0x5032:
    case 0x5022:
    case 0x5026:
    case 0x502a: v &= 0xffe0; break;
    }
    bool was_enabled = (m->stored[0x5036] & 0x80) != 0;
    m->stored[offset] = (uint8_t)(v >> 8);
    m->stored[offset + 1] = (uint8_t)v;
    if (offset == 0x5002) {
        uint32_t mail = word(m, 0x5000);
        m->stored[0x5000] &= 0x7f;
        rl_gc_dsp_mail(m, mail);
    }
    if (offset == 0x502a)
        ar_dma(m);
    if (offset == 0x5036) {
        if (!(v & 0x8000)) {
            m->aid_start_irq = 0;
        } else if (!was_enabled) {
            aid_reload(m);
            m->aid_start_irq = m->now + 17; /* Dolphin's 200 CPU-cycle startup delay */
        }
    }
}

void rl_gc_audio_update(rl_gc *m)
{
    if (m->stored[0x6c03] & 1) {
        unsigned period = ais_period(m);
        uint64_t elapsed = m->now * 8 - m->ais_phase;
        if (elapsed >= period) {
            uint64_t samples = elapsed / period;
            uint32_t old = word(m, 0x6c08);
            if (word(m, 0x6c0c) - old - 1u < samples)
                m->stored[0x6c03] |= 8;
            put(m, 0x6c08, old + (uint32_t)samples);
            m->ais_phase += samples * period;
        }
    }
    if (m->ax_irq && m->now >= m->ax_irq) {
        m->ax_irq = 0;
        m->dsp_control |= 0x80;
    }
    if (m->aid_start_irq && m->now >= m->aid_start_irq) {
        m->aid_start_irq = 0;
        m->dsp_control |= 8;
    }
    while (m->now >= m->aid_next) {
        aid_block(m);
        m->aid_next += aid_period(m);
    }
    if ((m->dsp_control & 0x200) && m->now >= m->ar_done)
        m->dsp_control = (m->dsp_control & ~0x200u) | 0x20;
}

static uint64_t audio_irqs(const rl_gc *m)
{
    uint64_t wake = (m->dsp_control & 0x200) ? m->ar_done : UINT64_MAX;
    if (m->ax_irq && m->ax_irq < wake)
        wake = m->ax_irq;
    if (m->aid_start_irq && m->aid_start_irq < wake)
        wake = m->aid_start_irq;
    return wake;
}

uint64_t rl_gc_audio_due(const rl_gc *m)
{
    uint64_t due = audio_irqs(m);
    if (m->aid_next < due)
        due = m->aid_next;
    if (m->stored[0x6c03] & 1) {
        uint64_t sample = (m->ais_phase + ais_period(m) + 7) / 8;
        if (sample < due)
            due = sample;
    }
    return due;
}

uint64_t rl_gc_audio_next(const rl_gc *m)
{
    uint64_t wake = audio_irqs(m);
    if ((m->stored[0x5036] & 0x80) && m->aid_next < wake)
        wake = m->aid_next;
    if ((m->stored[0x6c03] & 5) == 5) {
        uint32_t delta = word(m, 0x6c0c) - word(m, 0x6c08);
        uint64_t at = (m->ais_phase + (uint64_t)delta * ais_period(m) + 7) / 8;
        if (delta && at < wake)
            wake = at;
    }
    return wake;
}